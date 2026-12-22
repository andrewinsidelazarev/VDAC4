# Программа «SAVE TEST» — проверка записи дисковода 8 у ядра C64 VDAC4 (27.11.2026).
#
# Строки с «#» — пояснения, в программу C64 они не попадают (их выбрасывает make_savetest.py).
# Остальное — обычный BASIC V2 C64: make_savetest.py переводит его в токены (коды ключевых слов, как
# делает сам C64, когда вы набираете строку) и кладёт программой «SAVE TEST» на дискету SAVETEST.D64.
#
# Что делает программа при каждом запуске:
#   1. Открывает командный канал дисковода (OPEN 15,8,15): через него DOS 1541 сообщает об ошибках.
#   2. Читает с дискеты файл COUNT — сколько раз программа уже запускалась. Нет файла (ошибка 62
#      FILE NOT FOUND) — значит, запуск первый.
#   3. Стирает прежние COUNT и DATA (команда DOS «S0:» — SCRATCH) и пишет их заново:
#      COUNT — новый номер запуска, DATA — 16 строк букв, сдвинутых на номер запуска (2 сектора диска).
#      Содержимое DATA зависит от номера, поэтому старый файл за новый не сойдёт.
#   4. Читает DATA и COUNT обратно и сверяет с тем, что записала. Итог — «OK» или число расхождений.
# Номер на экране растёт от запуска к запуску, только если записи дисковода дошли до карты: меню F11
# при каждом открытии берёт образ .d64 с карты заново.
#
# Подпрограммы: 700 — строка номер I файла DATA в L$; 800 — прочитать ответ DOS: E — код (0 — без
# ошибок, 1 — «FILES SCRATCHED», 62 — файла нет), E$ — текст, T и S — дорожка и сектор.
# 900 — вывести ошибку DOS, 990 — закрыть файлы и закончить.
10 PRINT CHR$(147);"VDAC4 DISK 8 SAVE TEST":PRINT
20 B$="ABCDEFGHIJKLMNOPQRSTUVWXYZ":C$=B$+B$
30 OPEN 15,8,15
40 N=0:OPEN 2,8,2,"COUNT,S,R":GOSUB 800
50 IF E=0 THEN INPUT#2,N
60 CLOSE 2
70 IF E<>0 AND E<>62 THEN 900
80 N=N+1:PRINT "RUN NUMBER";N
90 IF N=1 THEN PRINT "(FIRST RUN ON THIS DISK)"
100 PRINT:PRINT "WRITING...";
110 PRINT#15,"S0:COUNT,DATA":GOSUB 800:IF E>1 THEN 900
120 OPEN 2,8,2,"COUNT,S,W":GOSUB 800:IF E THEN 900
130 PRINT#2,N:CLOSE 2:GOSUB 800:IF E THEN 900
140 OPEN 2,8,2,"DATA,S,W":GOSUB 800:IF E THEN 900
150 FOR I=1 TO 16:GOSUB 700:PRINT#2,L$:NEXT
160 CLOSE 2:GOSUB 800:IF E THEN 900
170 PRINT " OK"
180 PRINT "READING BACK...";:K=0
190 OPEN 2,8,2,"DATA,S,R":GOSUB 800:IF E THEN 900
200 FOR I=1 TO 16:GOSUB 700:INPUT#2,X$:IF X$<>L$ THEN K=K+1
210 NEXT:CLOSE 2
220 OPEN 2,8,2,"COUNT,S,R":GOSUB 800:IF E THEN 900
230 INPUT#2,M:CLOSE 2:IF M<>N THEN K=K+1
240 IF K THEN PRINT " FAILED:";K;"ERRORS":GOTO 990
250 PRINT " OK":PRINT
260 PRINT "ALL OK. NOW PRESS F11, OPEN THIS"
270 PRINT "DISK AGAIN AND RUN SAVE TEST."
280 PRINT "RUN NUMBER MUST BE";N+1
290 GOTO 990
700 R=I+N:R=R-INT(R/26)*26:L$=MID$(C$,R+1,26):RETURN
800 INPUT#15,E,E$,T,S:RETURN
900 PRINT:PRINT "DISK ERROR";E;E$;T;S
990 CLOSE 2:CLOSE 15:END
