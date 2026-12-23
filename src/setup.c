/*
 * Установщик русского перевода SemiSim (Windows и Linux).
 *
 * Что делает: ищет папку установленной игры, спрашивает подтверждение,
 * сохраняет оригиналы рядом с расширением .orig и кладёт на их место русские
 * файлы. Повторный запуск возвращает оригинал.
 *
 * Собран без внешних зависимостей: только WinAPI в Windows и POSIX в Linux.
 * Русские файлы кладутся рядом с программой в папке payload.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ctype.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <wchar.h>
#include <direct.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#define PATH_SEP '\\'
#else
#include <dirent.h>
#include <unistd.h>
#include <limits.h>
#define PATH_SEP '/'
#endif

#define JAR_NAME      "SemiSim-2.2.1.jar"
#define CFG_NAME      "SemiSim.cfg"
#define PATCH_NAME    "ru-patch.jar"
#define MARKER        "lib/app/" JAR_NAME
#define HELP_NAMES    "README.html", "examples.html"
#define PAYLOAD_JAR   "payload/" PATCH_NAME
#define PAYLOAD_H1    "payload/README.html"
#define PAYLOAD_H2    "payload/examples.html"
#define BACKUP_EXT    ".orig"
#define MAX_HITS      64
/* UTF-8 внутри программы; на Windows все операции с путями используют UTF-16. */
#define PATH_CAP 4096
#define TEXT_CAP (PATH_CAP + 2048)
#ifdef _WIN32
static int wide_path(const char *src, wchar_t *dst, size_t n)
{
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1,
                               dst, (int)n) != 0;
}

static int utf8_path(const wchar_t *src, char *dst, size_t n)
{
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, -1,
                               dst, (int)n, NULL, NULL) != 0;
}

static FILE *path_fopen(const char *path, const char *mode)
{
    wchar_t wpath[PATH_CAP], wmode[16];
    if (!wide_path(path, wpath, PATH_CAP) || !wide_path(mode, wmode, 16))
        return NULL;
    return _wfopen(wpath, wmode);
}

static int path_remove(const char *path)
{
    wchar_t wpath[PATH_CAP];
    return wide_path(path, wpath, PATH_CAP) ? _wremove(wpath) : -1;
}

static int path_rename(const char *from, const char *to)
{
    wchar_t wfrom[PATH_CAP], wto[PATH_CAP];
    return (wide_path(from, wfrom, PATH_CAP) && wide_path(to, wto, PATH_CAP))
        ? _wrename(wfrom, wto) : -1;
}

#define fopen path_fopen
#define remove path_remove
#define rename path_rename
#endif

static int is_directory(const char *path)
{
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    DWORD a;
    if (!wide_path(path, wpath, PATH_CAP)) return 0;
    a = GetFileAttributesW(wpath);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static int file_exists(const char *path)
{
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    DWORD a;
    if (!wide_path(path, wpath, PATH_CAP)) return 0;
    a = GetFileAttributesW(wpath);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static int join(char *out, size_t n, const char *a, const char *b)
{
    size_t len = strlen(a);
    int has_sep = len && (a[len-1] == '/' || a[len-1] == PATH_SEP);
    int r = snprintf(out, n, "%s%s%s", a, has_sep ? "" :
#ifdef _WIN32
                     "\\",
#else
                     "/",
#endif
                     b);
    if (r < 0 || (size_t)r >= n) {
        if (n) out[0] = 0;
        return 0;
    }
    return 1;
}

static int append_suffix(char *out, size_t n, const char *path, const char *suffix)
{
    size_t a = strlen(path), b = strlen(suffix);
    if (a >= n || b >= n - a) return 0;
    memcpy(out, path, a);
    memcpy(out + a, suffix, b + 1);
    return 1;
}

/* Копирование файла: сначала во временный, потом переименование, чтобы
 * не оставить игру с обрезанным файлом, если копирование прервётся. */
static int copy_file(const char *from, const char *to)
{
    FILE *in, *out;
    char buffer[65536];
    size_t n;
    char tmp[PATH_CAP];

    if (!append_suffix(tmp, sizeof tmp, to, ".tmp")) return 0;
    in = fopen(from, "rb");
    if (!in) {
        fprintf(stderr, "не удалось прочитать %s\n", from);
        return 0;
    }
    out = fopen(tmp, "wb");
    if (!out) {
        fclose(in);
        fprintf(stderr, "не удалось записать %s\n", tmp);
        return 0;
    }
    while ((n = fread(buffer, 1, sizeof buffer, in)) > 0) {
        if (fwrite(buffer, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            remove(tmp);
            fprintf(stderr, "ошибка записи %s\n", tmp);
            return 0;
        }
    }
    fclose(in);
    if (fclose(out) != 0) {
        remove(tmp);
        return 0;
    }
    remove(to);
    if (rename(tmp, to) != 0) {
        remove(tmp);
        fprintf(stderr, "не удалось заменить %s\n", to);
        return 0;
    }
    return 1;
}

/* Полный путь к самой программе — из него читаем приклеенный перевод. */
static int self_path(char *out, size_t n)
{
#ifdef _WIN32
    wchar_t wpath[PATH_CAP];
    DWORD written = GetModuleFileNameW(NULL, wpath, PATH_CAP);
    return written && written < PATH_CAP && utf8_path(wpath, out, n);
#else
    ssize_t len = readlink("/proc/self/exe", out, n - 1);
    if (len <= 0 || (size_t)len >= n - 1)
        return 0;
    out[len] = '\0';
    return 1;
#endif
}

static int self_dir(char *out, size_t n)
{
    char *slash;
    if (!self_path(out, n))
        return 0;
    slash = strrchr(out, '/');
#ifdef _WIN32
    {
        char *back = strrchr(out, '\\');
        if (back && (!slash || back > slash)) slash = back;
    }
#endif
    if (!slash) return 0;
    if (slash == out
#ifdef _WIN32
        || (slash == out + 2 && out[1] == ':')
#endif
       ) slash[1] = '\0';
    else *slash = '\0';
    return 1;
}

/* Дописать наш classpath ПЕРЕД игровым: JVM берёт первый найденный класс,
 * поэтому перевод перекрывает оригинал, а файлы игры остаются нетронутыми. */
static int add_classpath(const char *game)
{
    char cfg[PATH_CAP], line[512], tmp[PATH_CAP];
    FILE *in, *out;
    int written = 0;

    snprintf(cfg, sizeof cfg, "%s/lib/app/" CFG_NAME, game);
    if (!append_suffix(tmp, sizeof tmp, cfg, ".tmp")) return 0;
    in = fopen(cfg, "r");
    if (!in)
        return 0;
    out = fopen(tmp, "w");
    if (!out) {
        fclose(in);
        return 0;
    }
    while (fgets(line, sizeof line, in)) {
        if (strstr(line, PATCH_NAME))
            continue;                     /* не плодим дубли */
        if (!written && strncmp(line, "app.classpath=", 14) == 0) {
            /* наш classpath должен идти раньше игрового; вставляем один раз,
             * иначе строка продублируется по числу classpath в cfg */
            fprintf(out, "app.classpath=$APPDIR/%s\n", PATCH_NAME);
            written = 1;
        }
        fputs(line, out);
    }
    fclose(in);
    if (fclose(out) != 0) {
        remove(tmp);
        return 0;
    }
    if (written) {
        remove(cfg);
        if (rename(tmp, cfg) != 0) {
            remove(tmp);
            return 0;
        }
    } else {
        remove(tmp);
    }
    return written;
}

/* Убрать наш classpath — откат. */
static void remove_classpath(const char *game)
{
    char cfg[PATH_CAP], line[512], tmp[PATH_CAP];
    FILE *in, *out;
    snprintf(cfg, sizeof cfg, "%s/lib/app/" CFG_NAME, game);
    if (!append_suffix(tmp, sizeof tmp, cfg, ".tmp")) return;
    in = fopen(cfg, "r");
    if (!in)
        return;
    out = fopen(tmp, "w");
    if (!out) {
        fclose(in);
        return;
    }
    while (fgets(line, sizeof line, in)) {
        if (strstr(line, PATCH_NAME))
            continue;
        fputs(line, out);
    }
    fclose(in);
    fclose(out);
    remove(cfg);
    rename(tmp, cfg);
}

static void notify(const char *text);
static int confirm(const char *text);
static void fail(const char *text);

typedef struct {
    char path[MAX_HITS][PATH_CAP];
    int count;
} Candidates;

/* JAR и конфиг обязательны, в том числе при ручном выборе. */
static int valid_game(const char *dir)
{
    char probe[PATH_CAP];
    FILE *cfg;
    char line[512];
    int ok = 0;
    if (strlen(dir) >= PATH_CAP - 128 || !is_directory(dir) ||
        !join(probe, sizeof probe, dir, MARKER) || !file_exists(probe) ||
        !join(probe, sizeof probe, dir, "lib/app/" CFG_NAME) || !file_exists(probe))
        return 0;
    cfg = fopen(probe, "r");
    if (!cfg) return 0;
    while (fgets(line, sizeof line, cfg))
        if (strncmp(line, "app.classpath=", 14) == 0 &&
            !strstr(line, PATCH_NAME)) {
            ok = 1;
            break;
        }
    fclose(cfg);
    return ok;
}

static int canonical_path(const char *path, char *out)
{
#ifdef _WIN32
    wchar_t in[PATH_CAP], full[PATH_CAP];
    DWORD len;
    if (!wide_path(path, in, PATH_CAP)) return 0;
    len = GetFullPathNameW(in, PATH_CAP, full, NULL);
    if (!len || len >= PATH_CAP) return 0;
    while (len > 3 && (full[len-1] == L'\\' || full[len-1] == L'/'))
        full[--len] = 0;
    return utf8_path(full, out, PATH_CAP);
#else
    char *full = realpath(path, NULL);
    int ok = full && strlen(full) < PATH_CAP;
    if (ok) strcpy(out, full);
    free(full);
    return ok;
#endif
}

static int same_path(const char *a, const char *b)
{
#ifdef _WIN32
    wchar_t aw[PATH_CAP], bw[PATH_CAP];
    return wide_path(a, aw, PATH_CAP) && wide_path(b, bw, PATH_CAP) &&
           CompareStringOrdinal(aw, -1, bw, -1, TRUE) == CSTR_EQUAL;
#else
    return strcmp(a, b) == 0;
#endif
}

static void add_candidate(Candidates *hits, const char *dir)
{
    char canonical[PATH_CAP];
    int i;
    if (hits->count >= MAX_HITS || !canonical_path(dir, canonical) ||
        !valid_game(canonical)) return;
    for (i = 0; i < hits->count; i++)
        if (same_path(canonical, hits->path[i])) return;
    strcpy(hits->path[hits->count++], canonical);
}

static void scan(const char *dir, int depth, Candidates *hits)
{
    char full[PATH_CAP];
    if (depth < 0 || hits->count >= MAX_HITS) return;
    if (valid_game(dir)) {
        add_candidate(hits, dir);
        return;
    }
    if (depth == 0) return;
#ifdef _WIN32
    {
        WIN32_FIND_DATAW fd;
        wchar_t pattern[PATH_CAP];
        char name[PATH_CAP];
        HANDLE h;
        if (!join(full, sizeof full, dir, "*") ||
            !wide_path(full, pattern, PATH_CAP)) return;
        h = FindFirstFileW(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0 ||
                !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            if (utf8_path(fd.cFileName, name, PATH_CAP) &&
                join(full, sizeof full, dir, name))
                scan(full, depth - 1, hits);
        } while (hits->count < MAX_HITS && FindNextFileW(h, &fd));
        FindClose(h);
    }
#else
    {
        DIR *d = opendir(dir);
        struct dirent *entry;
        if (!d) return;
        while ((entry = readdir(d)) != NULL && hits->count < MAX_HITS) {
            struct stat st;
            if (entry->d_name[0] == '.') continue;
            if (join(full, sizeof full, dir, entry->d_name) &&
                lstat(full, &st) == 0 && S_ISDIR(st.st_mode))
                scan(full, depth - 1, hits);
        }
        closedir(d);
    }
#endif
}

static int env_path(const char *name, char *out)
{
#ifdef _WIN32
    wchar_t wname[64], value[PATH_CAP];
    DWORD len;
    if (!wide_path(name, wname, 64)) return 0;
    len = GetEnvironmentVariableW(wname, value, PATH_CAP);
    return len && len < PATH_CAP && utf8_path(value, out, PATH_CAP);
#else
    const char *value = getenv(name);
    if (!value || !*value || strlen(value) >= PATH_CAP) return 0;
    strcpy(out, value);
    return 1;
#endif
}

/* VDF: quoted strings, escaped backslash/quote, braces, // comments.
 * A token that exceeds PATH_CAP is ignored, never used truncated. */
static int vdf_token(FILE *in, char *out)
{
    int c, overflow = 0;
    size_t len = 0;
    do {
        c = fgetc(in);
        if (c == '/') {
            int next = fgetc(in);
            if (next == '/') {
                while ((c = fgetc(in)) != EOF && c != '\n') {}
            } else if (next != EOF) ungetc(next, in);
        }
    } while (c != EOF && isspace((unsigned char)c));
    if (c == EOF) return 0;
    if (c != '"') {
        out[0] = 0;
        return 1;
    }
    while ((c = fgetc(in)) != EOF && c != '"') {
        if (c == '\\') {
            int next = fgetc(in);
            if (next == '\\' || next == '"') c = next;
            else if (next != EOF) ungetc(next, in);
        }
        if (len + 1 < PATH_CAP) out[len++] = (char)c;
        else overflow = 1;
    }
    out[overflow || c == EOF ? 0 : len] = 0;
    return 1;
}

static int numeric_key(const char *s)
{
    if (!*s) return 0;
    while (*s) if (!isdigit((unsigned char)*s++)) return 0;
    return 1;
}

static int absolute_library(const char *s)
{
#ifdef _WIN32
    return (isalpha((unsigned char)s[0]) && s[1] == ':' &&
            (s[2] == '/' || s[2] == '\\')) ||
           (s[0] == '\\' && s[1] == '\\');
#else
    return s[0] == '/';
#endif
}

static void steam_common(const char *root, Candidates *hits)
{
    char common[PATH_CAP];
    if (join(common, sizeof common, root, "steamapps/common"))
        scan(common, 2, hits);
}

static void steam_root(const char *root, Candidates *hits)
{
    char path[PATH_CAP], key[PATH_CAP], value[PATH_CAP];
    FILE *in;
    steam_common(root, hits);
    if (!join(path, sizeof path, root, "steamapps/libraryfolders.vdf")) return;
    in = fopen(path, "rb");
    if (!in) return;
    while (hits->count < MAX_HITS && vdf_token(in, key)) {
        if (strcmp(key, "path") == 0 || numeric_key(key)) {
            if (!vdf_token(in, value)) break;
            if (absolute_library(value)) steam_common(value, hits);
        }
    }
    fclose(in);
}

#ifdef _WIN32
static void steam_registry(HKEY hive, REGSAM view, const wchar_t *field, Candidates *hits)
{
    HKEY key;
    char root[PATH_CAP];
    wchar_t value[PATH_CAP];
    DWORD bytes = sizeof value, type = 0;
    if (RegOpenKeyExW(hive, L"Software\\Valve\\Steam", 0,
                      KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS) return;
    if (RegQueryValueExW(key, field, NULL, &type,
                        (BYTE *)value, &bytes) == ERROR_SUCCESS &&
        type == REG_SZ && bytes >= sizeof(wchar_t) &&
        bytes <= sizeof value && bytes % sizeof(wchar_t) == 0 &&
        value[bytes / sizeof(wchar_t) - 1] == 0 &&
        utf8_path(value, root, PATH_CAP))
        steam_root(root, hits);
    RegCloseKey(key);
}
#endif

static void steam_discover(Candidates *hits)
{
    char root[PATH_CAP], path[PATH_CAP];
#ifdef _WIN32
    steam_registry(HKEY_CURRENT_USER, 0, L"SteamPath", hits);
    steam_registry(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, L"InstallPath", hits);
    steam_registry(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, L"InstallPath", hits);
    if (env_path("ProgramFiles(x86)", root) && join(path, sizeof path, root, "Steam"))
        steam_root(path, hits);
    if (env_path("ProgramFiles", root) && join(path, sizeof path, root, "Steam"))
        steam_root(path, hits);
#else
    const char *suffixes[] = {".steam/steam", ".local/share/Steam",
                              ".steam/root", ".steam/debian-installation",
                              ".var/app/com.valvesoftware.Steam/.local/share/Steam"};
    size_t i;
    if (env_path("HOME", root))
        for (i = 0; i < sizeof suffixes / sizeof suffixes[0]; i++)
            if (join(path, sizeof path, root, suffixes[i]))
                steam_root(path, hits);
    if (env_path("XDG_DATA_HOME", root) && join(path, sizeof path, root, "Steam"))
        steam_root(path, hits);
#endif
}

static void discover(const char *base, Candidates *hits)
{
    char home[PATH_CAP];
    scan(base, 3, hits);
    steam_discover(hits);
#ifdef _WIN32
    if (env_path("USERPROFILE", home))
#else
    if (env_path("HOME", home))
#endif
        scan(home, 4, hits);
}

#ifdef _WIN32
static int folder_dialog(char *out)
{
    BROWSEINFOW bi = {0};
    wchar_t path[PATH_CAP];
    PIDLIST_ABSOLUTE pidl;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 0;
    bi.lpszTitle = L"Выберите папку SemiSim (с каталогом lib)";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX;
    pidl = SHBrowseForFolderW(&bi);
    if (!pidl) { CoUninitialize(); return 0; }
    {
        int ok = SHGetPathFromIDListW(pidl, path) && utf8_path(path, out, PATH_CAP);
        CoTaskMemFree(pidl);
        CoUninitialize();
        return ok;
    }
}
#endif

/* 1: a valid selection, 0: cancelled, -1: invalid explicit argv.
 * All paths and selection are read-only until the later install confirmation. */
static int choose_game(const char *base, const char *explicit_path, char *out)
{
    static Candidates hits;
    char selected[PATH_CAP];
    int i;
    if (explicit_path) {
        if (!canonical_path(explicit_path, out) || !valid_game(out)) {
            fail("В указанной папке нет необходимых файлов SemiSim (JAR и действительный CFG).");
            return -1;
        }
        return 1;
    }
    hits.count = 0;
    discover(base, &hits);
#ifdef _WIN32
    for (i = 0; i < hits.count; i++) {
        char message[TEXT_CAP];
        wchar_t wide[TEXT_CAP];
        int choice;
        snprintf(message, sizeof message,
                 "Найдена копия SemiSim %d из %d:\n%s\n\n"
                 "Да — выбрать эту копию; Нет — следующая или выбор папки вручную; "
                 "Отмена — выйти без изменений.", i+1, hits.count, hits.path[i]);
        if (!wide_path(message, wide, TEXT_CAP)) return 0;
        choice = MessageBoxW(NULL, wide, L"Выбор SemiSim", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (choice == IDYES) {
            if (valid_game(hits.path[i])) { strcpy(out, hits.path[i]); return 1; }
            fail("Эта папка больше не содержит файлы SemiSim.");
        } else if (choice != IDNO) return 0;
    }
    for (;;) {
        if (!folder_dialog(selected)) return 0;
        if (canonical_path(selected, out) && valid_game(out)) return 1;
        fail("Выбранная папка не содержит JAR и CFG SemiSim. Выберите другую папку или отмените.");
    }
#else
    for (;;) {
        char line[PATH_CAP], *end;
        long choice;
        if (hits.count == 0) puts("Игра SemiSim автоматически не найдена.");
        else {
            puts("Найдены копии SemiSim:");
            for (i = 0; i < hits.count; i++) printf("  %d) %s\n", i+1, hits.path[i]);
        }
        printf("Номер копии, m — выбрать папку вручную, Enter — отмена: ");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) return 0;
        if (!strchr(line, '\n') && !feof(stdin)) {
            int c; while ((c = getchar()) != '\n' && c != EOF) {}
            fail("Слишком длинный ввод.");
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) return 0;
        if (strcmp(line, "m") == 0 || strcmp(line, "M") == 0) {
            printf("Введите полный путь к SemiSim (Enter — отмена): ");
            fflush(stdout);
            if (!fgets(selected, sizeof selected, stdin)) return 0;
            if (!strchr(selected, '\n') && !feof(stdin)) {
                int c; while ((c = getchar()) != '\n' && c != EOF) {}
                fail("Слишком длинный путь.");
                continue;
            }
            selected[strcspn(selected, "\r\n")] = 0;
            if (!selected[0]) return 0;
        } else {
            choice = strtol(line, &end, 10);
            if (*end || choice < 1 || choice > hits.count) {
                fail("Введите номер из списка или m.");
                continue;
            }
            strcpy(selected, hits.path[choice-1]);
        }
        if (canonical_path(selected, out) && valid_game(out)) return 1;
        fail("Выбранная папка не содержит JAR и CFG SemiSim.");
    }
#endif
}

/* Встроенные в установщик русские файлы.
 *
 * К концу собственного .exe приклеен блок:
 *   "SEMISIMPAYL" (11 байт) | int32 count | записи
 *   запись: char name[64] | int32 size | байты файла
 * Распаковывать ничего не нужно: файлы копируются как есть, поэтому
 * разбирать zip не требуется. */
#define PAYLOAD_MAGIC  "SEMISIMPAYL"
#define PAYLOAD_MAGIC_LEN 11
#define PAYLOAD_TAIL   "SEMISIMEND"
#define PAYLOAD_TAIL_LEN 10
#define ENTRY_NAME_LEN 64

static char temp_payload[3][PATH_CAP];

static void cleanup_temp(void)
{
    int i;
    for (i = 0; i < 3; i++) {
        if (temp_payload[i][0]) {
            remove(temp_payload[i]);
            temp_payload[i][0] = 0;
        }
    }
}

/* Извлечь встроенные файлы во временную папку игры.
 * Возвращает число извлечённых файлов или -1 при ошибке. */
static int extract_payload(const char *base)
{
    char self[PATH_CAP], chunk[PATH_CAP + 40];
    FILE *in, *entry;
    char magic[PAYLOAD_MAGIC_LEN];
    int count = 0, taken = 0, i;

    if (!self_path(self, sizeof self))
        return -1;
    in = fopen(self, "rb");
    if (!in)
        return -1;
    /* в хвосте файла: завершающий маркер и смещение блока */
    {
        char tail[PAYLOAD_TAIL_LEN];
        long long offset;
        if (fseek(in, -(long)(PAYLOAD_TAIL_LEN + 8), SEEK_END) != 0 ||
            fread(tail, 1, PAYLOAD_TAIL_LEN, in) != PAYLOAD_TAIL_LEN ||
            memcmp(tail, PAYLOAD_TAIL, PAYLOAD_TAIL_LEN) != 0) {
            fclose(in);
            return -1;   /* установщик собран без встроенных файлов */
        }
        if (fread(&offset, sizeof offset, 1, in) != 1 || offset <= 0) {
            fclose(in);
            return -1;
        }
        if (fseek(in, (long)offset, SEEK_SET) != 0) {
            fclose(in);
            return -1;
        }
    }
    if (fread(magic, 1, PAYLOAD_MAGIC_LEN, in) != PAYLOAD_MAGIC_LEN ||
        memcmp(magic, PAYLOAD_MAGIC, PAYLOAD_MAGIC_LEN) != 0) {
        fclose(in);
        return -1;
    }
    if (fread(&count, sizeof count, 1, in) != 1 || count <= 0 || count > 16) {
        fclose(in);
        return -1;
    }
    for (i = 0; i < count; i++) {
        char name[ENTRY_NAME_LEN];
        int size;
        if (fread(name, 1, ENTRY_NAME_LEN, in) != ENTRY_NAME_LEN) break;
        name[ENTRY_NAME_LEN - 1] = 0;
        if (fread(&size, sizeof size, 1, in) != 1 || size <= 0) break;
        snprintf(chunk, sizeof chunk, "%s.tmp_payload", base);
        entry = fopen(chunk, "wb");
        if (!entry) break;
        {
            char buf[65536];
            int left = size;
            while (left > 0) {
                size_t want = (size_t)(left < (int)sizeof buf ? left : (int)sizeof buf);
                size_t got = fread(buf, 1, want, in);
                if (got == 0) break;
                fwrite(buf, 1, got, entry);
                left -= (int)got;
            }
        }
        fclose(entry);
        if (taken < 3) {
            char filename[ENTRY_NAME_LEN + 32];
            snprintf(filename, sizeof filename, ".semisim_payload_%d_%s", taken, name);
            if (strchr(name, '/') || strchr(name, '\\') ||
                !join(temp_payload[taken], PATH_CAP, base, filename) ||
                rename(chunk, temp_payload[taken]) != 0) {
                temp_payload[taken][0] = 0;
                remove(chunk);
            } else {
                taken++;
            }
        } else {
            remove(chunk);
        }
    }
    fclose(in);
    return taken;
}

/* Перевод UTF-8 в UTF-16 для WinAPI.
 *
 * MessageBoxA ждёт ANSI в кодировке системы (у русской Windows это cp1251),
 * а исходник у нас в UTF-8: русский текст превратился бы в мусор. Поэтому
 * весь текст идёт только через MessageBoxW. */
#ifdef _WIN32
static void to_wide(const char *src, wchar_t *dst, size_t n)
{
    int written = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, (int) n);
    if (written <= 0 && n >= 2) { dst[0] = L'?'; dst[1] = 0; }
}
#endif

static int confirm(const char *text)
{
#ifdef _WIN32
    wchar_t wide[TEXT_CAP], title[128];
    to_wide(text, wide, TEXT_CAP);
    to_wide("Установка русского перевода SemiSim", title, 128);
    return MessageBoxW(NULL, wide, title, MB_OKCANCEL | MB_ICONQUESTION) == IDOK;
#else
    char answer[8];
    printf("%s [y/N] ", text);
    fflush(stdout);
    if (!fgets(answer, sizeof answer, stdin))
        return 0;
    answer[strcspn(answer, "\r\n")] = 0;
    return strcmp(answer, "y") == 0 || strcmp(answer, "Y") == 0 ||
           strcmp(answer, "yes") == 0 || strcmp(answer, "да") == 0 ||
           strcmp(answer, "Да") == 0;
#endif
}

static void notify(const char *text)
{
#ifdef _WIN32
    wchar_t wide[TEXT_CAP], title[128];
    to_wide(text, wide, TEXT_CAP);
    to_wide("Русский перевод SemiSim", title, 128);
    MessageBoxW(NULL, wide, title, MB_OK | MB_ICONINFORMATION);
#else
    printf("%s\n", text);
    (void) getchar();
#endif
}

static void fail(const char *text)
{
#ifdef _WIN32
    wchar_t wide[TEXT_CAP], title[128];
    to_wide(text, wide, TEXT_CAP);
    to_wide("Не получилось", title, 128);
    MessageBoxW(NULL, wide, title, MB_OK | MB_ICONERROR);
#else
    fprintf(stderr, "%s\n", text);
#endif
}

int main(int argc, char **argv)
{
    char base[PATH_CAP], game[PATH_CAP];
    char src[PATH_CAP], probe[PATH_CAP];
    char text[TEXT_CAP];
    const char *help_names[2] = { HELP_NAMES };
    const char *embedded_help1 = NULL, *embedded_help2 = NULL;
    const char *explicit_path = argc > 1 ? argv[1] : NULL;
    int embedded, selected, replaced = 0, i;
#ifdef _WIN32
    char utf8_arg[PATH_CAP];
    int wide_argc;
    wchar_t **wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
    SetConsoleOutputCP(65001);
    if (!wide_argv) return 1;
    explicit_path = NULL;
    if (wide_argc > 1) {
        if (!utf8_path(wide_argv[1], utf8_arg, PATH_CAP)) {
            LocalFree(wide_argv);
            fail("Не удалось прочитать указанный путь.");
            return 1;
        }
        explicit_path = utf8_arg;
    }
    LocalFree(wide_argv);
#endif

    if (!self_dir(base, sizeof base)) {
        fail("Не удалось определить папку программы.");
        return 1;
    }
    selected = choose_game(base, explicit_path, game);
    if (selected <= 0) {
        if (selected == 0) fprintf(stderr, "Отменено — ничего не изменено.\n");
        return selected < 0 ? 1 : 0;
    }
    fprintf(stderr, "Папка игры: %s\n", game);

    /* Повторный запуск: бэкап есть — это откат */
    join(probe, sizeof probe, game, "lib/app/" PATCH_NAME);
    if (file_exists(probe)) {
        snprintf(text, sizeof text,
                 "Русский перевод уже установлен в эту копию игры.\n"
                 "Вернуть английский оригинал?\n\n%s", game);
        if (confirm(text)) {
            char patch[PATH_CAP];
            if (!valid_game(game)) { fail("Папка игры больше недействительна."); return 1; }
            remove_classpath(game);
            snprintf(patch, sizeof patch, "%s/lib/app/" PATCH_NAME, game);
            if (file_exists(patch))
                remove(patch);
            notify("Русский перевод отключён. Игра снова на английском.\n"
                   "Файлы игры не изменялись.");
            return 0;
        }
        fprintf(stderr, "Отменено — ничего не изменено.\n");
        return 0;
    }

    snprintf(text, sizeof text,
             "Установить русский перевод в:\n%s\n\n"
             "Файлы игры не изменяются: рядом появится файл " PATCH_NAME "\n"
             "и он будет прописан первым в classpath.\n"
             "Исходная справка сохранится с расширением .orig", game);
    if (!confirm(text)) {
        fprintf(stderr, "Отменено — ничего не изменено.\n");
        return 0;
    }

    /* Подтверждение уже получено. До него не создаём даже временные файлы. */
    if (!valid_game(game)) {
        fail("Папка игры больше не содержит необходимых файлов.");
        return 1;
    }
    atexit(cleanup_temp);
    embedded = extract_payload(base);
    if (embedded > 0) {
        snprintf(src, sizeof src, "%s", temp_payload[0]);
        embedded_help1 = embedded > 1 ? temp_payload[1] : NULL;
        embedded_help2 = embedded > 2 ? temp_payload[2] : NULL;
    } else {
        if (!join(src, sizeof src, base, PAYLOAD_JAR)) return 1;
    }
    if (!file_exists(src)) {
        fail("Рядом с установщиком нет пакета перевода payload/" PATCH_NAME ".");
        return 1;
    }

    /* Кладём рядом с игрой наш пакет с переводом и прописываем его в classpath.
     * Файлы игры при этом не трогаем вообще. */
    {
        char patch[PATH_CAP];
        snprintf(patch, sizeof patch, "%s/lib/app/" PATCH_NAME, game);
        if (!copy_file(src, patch)) {
            notify("Не удалось записать файл перевода.");
            return 1;
        }
        replaced++;
        if (!add_classpath(game)) {
            notify("Не удалось прописать перевод в " CFG_NAME "\n"
                   "Скопируйте вручную: lib\\" PATCH_NAME "\n"
                   "в начало строк app.classpath= в файле " CFG_NAME);
            return 1;
        }
    }

    /* Русская справка кладётся рядом с игрой */
    for (i = 0; i < 2; i++) {
        char payload[PATH_CAP], target[PATH_CAP], backup[PATH_CAP];
        if (embedded_help1 && embedded_help2) {
            snprintf(payload, sizeof payload, "%s", i == 0 ? embedded_help1 : embedded_help2);
        } else {
            join(payload, sizeof payload, base, i == 0 ? PAYLOAD_H1 : PAYLOAD_H2);
        }
        if (!file_exists(payload))
            continue;
        snprintf(target, sizeof target, "%s/lib/app/%s", game, help_names[i]);
        if (!append_suffix(backup, sizeof backup, target, BACKUP_EXT)) continue;
        if (file_exists(target) && !file_exists(backup))
            copy_file(target, backup);
        copy_file(payload, target);
    }
    cleanup_temp();

    if (replaced == 0) {
        fprintf(stderr, "Ни один файл игры не заменён.\n");
        return 1;
    }

    cleanup_temp();

    snprintf(text, sizeof text,
             "Готово.\n\n"
             "Теперь запускайте SemiSim из Steam — интерфейс будет на русском.\n\n"
             "Файлы игры не изменялись.\n\n"
             "Вернуть английский: запустите установщик ещё раз.");
    notify(text);
    return 0;
}
