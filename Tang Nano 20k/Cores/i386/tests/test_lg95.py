from pathlib import Path
import subprocess,os,tempfile
root=Path(__file__).resolve().parents[1]
# Используем сгенерированный шрифт VGA только в каталоге теста.
wd=Path(tempfile.mkdtemp(prefix='pc-lg95-',dir=os.environ.get('PC_TEST_DIR',root)))
bench=(root/'tests/tb_scaler.sv').read_text('utf8')
bench=bench[:bench.index('    // --- сверка ---')]
bench=bench.replace('parameter LINES = 400;', 'parameter LINES = 480;')
bench=bench[:bench.index('    function [17:0] color')]+"""    reg [7:0] glyphs [0:4095];
    initial $readmemh("font8x16.hex",glyphs);
    function [17:0] color(input [9:0] row, input [9:0] px);
        integer a;
        begin
           a = 16 * (32+((px/8+row/16*80)%95)) + row%16;
           color = { {6{glyphs[a][7-px%8]}}, {6{px%20 == (row/20)%20}},
                     {6{row%20 == (px/20)%20}} };
        end
    endfunction

"""+bench[bench.index('    // --- упрощённая машина ---'):]
bench+="""
    integer f,vs=0,count=0;
    reg vs_q=0;
    initial begin f=$fopen("captured.hex","w"); #400 hrun=1; end
    always @(posedge hclk) begin
        vs_q<=o_vs;
        if (o_vs && !vs_q) vs=vs+1;
        if (vs==2 && o_de) begin
            $fdisplay(f,"%06x",o_rgb);
            count=count+1;
        end
        if(vs == 3) begin
           $fclose(f);
           $display("frame length %d",count);
           $finish;
        end
    end
    initial begin #60_000_000 $fatal; end
endmodule
"""
(wd/'bench.sv').write_text(bench,'utf8')
font=(root/'fpga/gen/font8x16.hex').read_bytes()
(wd/'font8x16.hex').write_bytes(font)
tool=Path(r"E:\zx\tools\rtl\ucrt64\bin")
env=dict(os.environ,TMP=str(wd),TEMP=str(wd),PATH=str(tool)+os.pathsep+os.environ['PATH'])
subprocess.run([str(tool/'iverilog.exe'),'-g2012','-DPC_SIM','-o','test.vvp','bench.sv',str(root/'fpga/pc_scaler.sv')],env=env,cwd=wd,check=True)
subprocess.run([str(tool/'vvp.exe'),'-n','test.vvp'],env=env,cwd=wd,check=True,timeout=300)
actual=[int(s,16) for s in (wd/'captured.hex').read_text().splitlines()]
assert len(actual)==720*480
font=bytes.fromhex(font.decode('ascii'))
W=[0,0,0,1,1,2,3,4,6,8,10,12,13,14,15,15,16,16,16]
def levels(y,x):
    return [63*((font[16*(32+(x//8+y//16*80)%95)+y%16]>>(7-x%8))&1),63*(x%20==y//20%20),63*(y%20==x//20%20)]
def avg(a,b,w):return [(l*(16-w)+r*w+8)//16 for l,r in zip(a,b)]
def scale(a):return [(v<<2)+(v>>4) for v in a]
def pack(a):return a[0]*65536+a[1]*256+a[2]
def horiz(row,j):
    x=j*20//19
    run=row[max(0,x-2):x+4]
    same=run[2:]==run[:-2]
    return scale(avg(row[x],row[x+1],8 if same else W[j%19]))
rows=[]
for y in range(480):
    line=[levels(y,x) for x in range(640)]
    rows.append([horiz(line,j) for j in range(608)])
bad=0; vertical=[0]*20; horizontal=[0]*20
for y in range(480):
    for x in range(720):
        dx=x-56; dy=y-12
        val=actual[y*720+x]
        ref=0
        if 0<=dx<608 and 0<=dy<456:
            i=dy*20//19
            ref=pack(avg(rows[i][dx],rows[i+1][dx],W[dy%19]))
            if dx%19==9:horizontal[dx//19%20]=max(horizontal[dx//19%20],val&255)
            if dy%19==9:vertical[dy//19%20]=max(vertical[dy//19%20],(val>>8)&255)
        if val!=ref:
            if bad<4:print('mismatch',x,y,hex(val),hex(ref))
            bad+=1
print('single pixel lines, min peak horizontal/vertical',min(horizontal),min(vertical),'of 255')
print('pixel errors:',bad)
assert not bad and min(horizontal)>=127 and min(vertical)>=127
print('PASS glyphs, 95 ASCII codes, 20 phases, 345600 pixels')
print('Test output:',wd)
