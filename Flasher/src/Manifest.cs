// SPDX-License-Identifier: Apache-2.0
// Что программа берёт из сети (с 26.12.2026 — с Git-сервера автора платы, прежде с GitHub; Download.cs) и как
// пишет опись firmware.ini в папке firmware.
//
// Списка прошивок на GitHub нет (10.11.2026): опись, которую надо было обновлять при каждом пуше образов,
// отставала от них — и программа отказывалась качать. Теперь пути образов в репозитории VDAC4 — здесь, в
// программе; целость каждого скачанного файла сверяется с хэшем git того же коммита (API сервера), версии
// читаются из файлов репозитория того же коммита:
//   ESP   — строка VERSION в firmware.sha256 (там же SHA-256 образа firmware.factory.bin);
//   BL616 — последний #define FW_VERSION в Tang Nano 20k/BL616/app/main.c;
//   ПЛИС  — колонка версии в таблице слотов Tang Nano 20k/Firmware/README.md.
// Шрифты ПЗУ FT812 (слот 2 flash Tang, образ VD4FONT1 romfonts.bin) — тоже в комплекте (24.11.2026, слово
// пользователя: «Шрифт прошивать и стирать нужно»). До этого их в комплекте не было (данные Bridgetek), и на
// новой плате слот 2 оставался пустым: ядро FT812 без шрифтов ПЗУ — CMD_TEXT и надписи кнопок не рисуются.
// Скачав комплект, программа пишет firmware.ini (Make): по нему FirmwareSet.Load сверяет файлы и потом,
// без сети.
// 21.12.2026 в комплект добавлены (слово пользователя):
//   образ BL616 для Tang Nano 20K rev 3920/3921 — «Напиши вариант прошивки для 3921», «чтобы пользователь в
//   прошивальнике флажками выбирал бы свою ревизию». У этих плат другие выводы SPI между BL616 и ПЛИС, поэтому
//   и образ свой; какой из двух писать, пользователь выбирает на шаге 2;
//   ядро ОС (2D-ускоритель, 720p) в слот 4 flash Tang — «ядро 2D-ускоритель тоже должен быть включен в комплект».
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;

namespace Vdac4Flasher
{
    /// <summary>Файл комплекта: куда положить в папке firmware и где он лежит в репозитории VDAC4.</summary>
    public class FirmwareEntry
    {
        public string Local;      // путь от папки firmware (esp\firmware.factory.bin)
        public string Repo;       // путь в репозитории (ESP32 S3 Zero N8R8/Firmware/…)
        public string Sha256 = "";   // сумма содержимого (у .fs — байтов битстрима), для описи
    }

    public static class Manifest
    {
        public const string EspRepo = "ESP32 S3 Zero N8R8/Firmware/firmware/vdac4/firmware.factory.bin";
        public const string EspSumsRepo = "ESP32 S3 Zero N8R8/Firmware/firmware/vdac4/firmware.sha256";
        public const string Bl616Repo = "Tang Nano 20k/BL616/firmware/vdac4_copro_bl616.bin";
        /// <summary>Тот же BL616 для плат rev 3920/3921 (app/board_rev.h): MOSI на GPIO3, MISO на GPIO2 вместо 27 и 30.
        /// Версия у обоих образов одна — FW_VERSION в app/main.c.</summary>
        public const string Bl616Repo3921 = "Tang Nano 20k/BL616/firmware/vdac4_copro_bl616_3921.bin";
        public const string Bl616Local = @"bl616\vdac4_copro_bl616.bin";
        public const string Bl616Local3921 = @"bl616\vdac4_copro_bl616_3921.bin";
        public const string Bl616MainRepo = "Tang Nano 20k/BL616/app/main.c";
        public const string TangReadmeRepo = "Tang Nano 20k/Firmware/README.md";
        /// <summary>Образы ядер по номеру слота flash Tang (слот 2 — шрифты, ниже).</summary>
        public static readonly string[] SlotRepo = {
            "Tang Nano 20k/Firmware/firmware/ts_fb_hdmi_top.fs", "Tang Nano 20k/Firmware/firmware/ts_fb_slot1.fs",
            null, "Tang Nano 20k/Firmware/firmware/ts_fb_video.bin", "Tang Nano 20k/Firmware/firmware/os_core.bin"
        };
        /// <summary>Слоты ядер: 0 — TS-Config, 1 — FT812, 3 — видео, 4 — ядро ОС (2D-ускоритель).</summary>
        public static readonly int[] Slots = { 0, 1, 3, 4 };
        /// <summary>Шрифты ПЗУ FT812 для слота 2 — в той же папке, что образы ядер (тот же список каталога API).
        /// Онлайн-обновление берёт файлы этой папки по точным именам ядер — этот файл оно не трогает.</summary>
        public const string FontsRepo = "Tang Nano 20k/Firmware/firmware/romfonts.bin";
        public const string FontsLocal = @"tang\romfonts.bin";

        /// <summary>Образы комплекта по порядку: ESP, BL616 (rev 3923), слоты ПЛИС 0, 1, 3, 4, шрифты FT812 (слот 2),
        /// BL616 для rev 3920/3921 — последним (Make находит записи по пути в репозитории, не по номеру).</summary>
        public static List<FirmwareEntry> Entries()
        {
            var list = new List<FirmwareEntry>();
            list.Add(new FirmwareEntry { Local = @"esp\firmware.factory.bin", Repo = EspRepo });
            list.Add(new FirmwareEntry { Local = Bl616Local, Repo = Bl616Repo });
            foreach (int slot in Slots)
                list.Add(new FirmwareEntry { Local = @"tang\" + RepoName(SlotRepo[slot]), Repo = SlotRepo[slot] });
            list.Add(new FirmwareEntry { Local = FontsLocal, Repo = FontsRepo });
            list.Add(new FirmwareEntry { Local = Bl616Local3921, Repo = Bl616Repo3921 });
            return list;
        }

        /// <summary>Запись комплекта по пути в репозитории.</summary>
        public static FirmwareEntry ByRepo(List<FirmwareEntry> entries, string repo)
        {
            var e = entries.Find(x => x.Repo == repo);
            if (e == null) throw new ArgumentException("в комплекте нет " + repo);
            return e;
        }

        /// <summary>Проверка содержимого скачанного файла комплекта по его пути в репозитории (FlashException — негоден).</summary>
        public static void CheckContent(string repo, byte[] content, string name)
        {
            if (repo == EspRepo) FirmwareSet.CheckEsp(content);
            else if (repo == Bl616Repo) FirmwareSet.CheckBl616Board(content, 3923);
            else if (repo == Bl616Repo3921) FirmwareSet.CheckBl616Board(content, 3921);
            else if (repo == FontsRepo) FirmwareSet.FontSpans(content, name);   // заголовок и куски VD4FONT1
            else FirmwareSet.CheckGowin(content);
        }

        static string RepoName(string repo) { return repo.Substring(repo.LastIndexOf('/') + 1); }

        /// <summary>Версии и сумма образа ESP из файлов репозитория (пусто — не нашлось).</summary>
        public class Versions
        {
            public string Esp = "", EspFactorySha256 = "", Bl616 = "", Tang = "";
        }

        public static Versions ReadVersions(string espSums, string bl616Main, string tangReadme)
        {
            var v = new Versions();
            foreach (string raw in espSums.Split('\n')) {
                string line = raw.Trim();
                if (line.StartsWith("VERSION ")) v.Esp = line.Substring(8).Trim();
                var m = Regex.Match(line, @"^([0-9A-Fa-f]{64})\s+\*?firmware\.factory\.bin$");
                if (m.Success) v.EspFactorySha256 = m.Groups[1].Value.ToLowerInvariant();
            }
            // последний FW_VERSION: первый — у моста FTC_BRIDGE (#ifdef), второй — у прошивки
            Match fv = null;
            foreach (Match m in Regex.Matches(bl616Main, @"^\s*#define\s+FW_VERSION\s+(0x[0-9A-Fa-f]+|\d+)", RegexOptions.Multiline)) fv = m;
            if (fv != null) {
                string g = fv.Groups[1].Value;
                v.Bl616 = (g.StartsWith("0x") ? Convert.ToInt32(g.Substring(2), 16) : int.Parse(g)).ToString();
            }
            var tang = new List<string>();
            foreach (int slot in Slots) {
                var m = Regex.Match(tangReadme, @"\]\(firmware/" + Regex.Escape(RepoName(SlotRepo[slot])) + @"\)\s*\|\s*(\d+\.\d+)");
                tang.Add(m.Success ? m.Groups[1].Value : "?");
            }
            v.Tang = string.Join(" / ", tang.ToArray());
            return v;
        }

        /// <summary>Опись firmware.ini для папки firmware: пути, адреса, суммы, версии; commit — откуда скачан комплект.</summary>
        public static string Make(List<FirmwareEntry> entries, Versions v, string commit, string downloaded)
        {
            var sb = new StringBuilder();
            sb.Append("; Прошивки VDAC4 для «Первой прошивки VDAC4»: что и куда записывать. Опись пишет сама программа, скачав\r\n");
            sb.Append("; комплект с " + GitServer.Host + " (" + GitServer.Repo + "): пути file/slotN — от папки firmware рядом с программой, repo — путь\r\n");
            sb.Append("; в репозитории. По суммам sha256 программа сверяет файлы перед прошивкой (у .fs — по байтам битстрима).\r\n\r\n");
            FirmwareEntry esp = ByRepo(entries, EspRepo), bl = ByRepo(entries, Bl616Repo), bl3921 = ByRepo(entries, Bl616Repo3921);
            sb.Append("[esp]\r\n");
            sb.Append("; ESP32-S3 Zero (N8R8): полный образ — загрузчик, таблица разделов, приложение (merged)\r\n");
            sb.Append("file = " + esp.Local + "\r\n");
            sb.Append("repo = " + esp.Repo + "\r\n");
            sb.Append("address = 0x0\r\nflash_size = 8M\r\n");
            sb.Append("version = " + v.Esp + "\r\n");
            sb.Append("sha256 = " + esp.Sha256 + "\r\n\r\n");
            sb.Append("[bl616]\r\n");
            sb.Append("; BL616 модуля Tang Nano 20K: сопроцессор FT812 и кэш ядер VDAC4 — с 0x40000;\r\n");
            sb.Append("; FPGA Partner Sipeed с 0x0 (USB-JTAG для ПЛИС) не трогается.\r\n");
            sb.Append("; Два образа одной версии: file — для платы rev 3923, file_3921 — для rev 3920 и 3921 (другие выводы\r\n");
            sb.Append("; SPI между BL616 и ПЛИС). Какой писать, пользователь выбирает на шаге 2 по номеру на обороте платы.\r\n");
            sb.Append("file = " + bl.Local + "\r\n");
            sb.Append("repo = " + bl.Repo + "\r\n");
            sb.Append("address = 0x40000\r\n");
            sb.Append("version = " + v.Bl616 + "\r\n");
            sb.Append("sha256 = " + bl.Sha256 + "\r\n");
            sb.Append("file_3921 = " + bl3921.Local + "\r\n");
            sb.Append("repo_3921 = " + bl3921.Repo + "\r\n");
            sb.Append("sha256_3921 = " + bl3921.Sha256 + "\r\n\r\n");
            sb.Append("[tang]\r\n");
            sb.Append("; flash ПЛИС: слот 0 (0x000000) — TS-Config, грузится при включении; слот 1 (0x100000) — FT812;\r\n");
            sb.Append("; слот 3 (0x300000) — ядро видео; слот 4 (0x400000) — ядро ОС (2D-ускоритель)\r\n");
            var slots = new List<FirmwareEntry>();
            foreach (int slot in Slots) slots.Add(ByRepo(entries, SlotRepo[slot]));
            for (int i = 0; i < Slots.Length; i++) sb.Append("slot" + Slots[i] + " = " + slots[i].Local + "\r\n");
            for (int i = 0; i < Slots.Length; i++) sb.Append("repo_slot" + Slots[i] + " = " + slots[i].Repo + "\r\n");
            sb.Append("version = " + v.Tang + "\r\n");
            for (int i = 0; i < Slots.Length; i++) sb.Append("sha256_slot" + Slots[i] + " = " + slots[i].Sha256 + "\r\n");
            FirmwareEntry fonts = ByRepo(entries, FontsRepo);
            sb.Append("; шрифты ПЗУ FT812 — образ VD4FONT1 целиком в слот 2 с 0x200000 (куски по адресам ПЗУ FT812 раскладывает ESP);\r\n");
            sb.Append("; слот стирается целиком и пишется шагом 4, его можно пропустить (без шрифтов ядро FT812 не рисует текст)\r\n");
            sb.Append("fonts = " + fonts.Local + "\r\n");
            sb.Append("repo_fonts = " + fonts.Repo + "\r\n");
            sb.Append("sha256_fonts = " + fonts.Sha256 + "\r\n");
            if (!string.IsNullOrEmpty(commit)) {
                sb.Append("\r\n[source]\r\n");
                sb.Append("; откуда и когда скачан комплект\r\n");
                sb.Append("commit = " + commit + "\r\n");
                sb.Append("downloaded = " + downloaded + "\r\n");
            }
            return sb.ToString();
        }

        /// <summary>Опись по файлам рабочей копии репозитория v4 (комплект выпуска и проверки на ПК).</summary>
        public static string MakeFromRepo(string v4)
        {
            Func<string, string> local = repo => Path.Combine(v4, repo.Replace('/', '\\'));
            var entries = Entries();
            foreach (var e in entries) e.Sha256 = FirmwareSet.ContentSha256(e.Repo, File.ReadAllBytes(local(e.Repo)));
            var v = ReadVersions(File.ReadAllText(local(EspSumsRepo)), File.ReadAllText(local(Bl616MainRepo)),
                                 File.ReadAllText(local(TangReadmeRepo)));
            return Make(entries, v, null, null);
        }
    }
}
