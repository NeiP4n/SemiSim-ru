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

#define SUPPORTED_VERSION "2.2.1"
#define GAME_JAR_PREFIX "SemiSim"
#define JPACKAGE_XML ".jpackage.xml"
#define MAX_VERSION 64
#define MAX_JAR_NAME 256
#define EXIT_NO_GAME 2
#define EXIT_UNKNOWN_VER 3
#define EXIT_BAD_VER 4
#define CFG_NAME      "SemiSim.cfg"
#define PATCH_NAME    "ru-patch.jar"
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
        ? (MoveFileExW(wfrom, wto, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1)
        : -1;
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
    out = fopen(tmp, "wbx");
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
    {
        int ok = !ferror(in);
        fclose(in);
        if (fclose(out) != 0) ok = 0;
        if (!ok) { remove(tmp); return 0; }
    }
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

/* Only our own exact classpath entry is removed; keep other cfg bytes,
 * including newline style and comments mentioning the patch. */
#define PATCH_LINE "app.classpath=$APPDIR/" PATCH_NAME
#define PATCH_LINE_WIN "app.classpath=$APPDIR\\" PATCH_NAME
static int is_patch_line(const char *line)
{
    size_t n = strcspn(line, "\r\n");
    return (n == strlen(PATCH_LINE) && !memcmp(line, PATCH_LINE, n)) ||
           (n == strlen(PATCH_LINE_WIN) && !memcmp(line, PATCH_LINE_WIN, n));
}

static int change_classpath(const char *app, int install)
{
    char cfg[PATH_CAP], tmp[PATH_CAP], line[4096];
    FILE *in, *out;
    int inserted = 0, start = 1, ok = 1;
    if (!join(cfg, sizeof cfg, app, CFG_NAME) ||
        !append_suffix(tmp, sizeof tmp, cfg, ".tmp")) return 0;
    in = fopen(cfg, "rb");
    if (!in) return 0;
    out = fopen(tmp, "wbx");
    if (!out) { fclose(in); return 0; }
    while (fgets(line, sizeof line, in)) {
        int complete = strchr(line, '\n') != NULL || feof(in);
        if (start && complete && is_patch_line(line)) {
            start = complete;
            continue;
        }
        if (install && !inserted && start && !strncmp(line, "app.classpath=", 14)) {
            const char *entry = line + 14;
            const char *patch_line = !strncmp(entry, "$APPDIR\\", 8)
                ? PATCH_LINE_WIN : PATCH_LINE;
            if (fputs(patch_line, out) == EOF ||
                fputs(strstr(line, "\r\n") ? "\r\n" : "\n", out) == EOF) ok = 0;
            inserted = 1;
        }
        if (fputs(line, out) == EOF) ok = 0;
        start = complete;
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (!ok || (install && !inserted) || rename(tmp, cfg) != 0) {
        remove(tmp);
        return 0;
    }
    return 1;
}

/* Returns 1 for an exact active patch entry, 0 if absent, -1 on I/O error. */
static int patch_in_classpath(const char *app)
{
    char path[PATH_CAP], line[4096];
    FILE *cfg;
    int active = 0, start = 1;
    if (!join(path, sizeof path, app, CFG_NAME) || !(cfg = fopen(path, "rb")))
        return -1;
    while (fgets(line, sizeof line, cfg)) {
        int complete = strchr(line, '\n') != NULL || feof(cfg);
        if (start && complete && is_patch_line(line)) active = 1;
        start = complete;
    }
    if (ferror(cfg)) active = -1;
    fclose(cfg);
    return active;
}

/* Steam puts the HTML help at the game root (both layouts). Older
 * copies can keep it next to the CFG. Resolve each page separately and
 * prefer the root. During rollback, the existing .orig identifies the
 * actual location that was patched, even if the target has disappeared. */
static int help_paths(const char *game, const char *app, int index,
                      char *target, char *backup)
{
    const char *names[] = { HELP_NAMES };
    char root_target[PATH_CAP], root_backup[PATH_CAP];
    char app_target[PATH_CAP], app_backup[PATH_CAP];
    int root_saved, app_saved, use_root;
    if (!join(root_target, PATH_CAP, game, names[index]) ||
        !append_suffix(root_backup, PATH_CAP, root_target, BACKUP_EXT) ||
        !join(app_target, PATH_CAP, app, names[index]) ||
        !append_suffix(app_backup, PATH_CAP, app_target, BACKUP_EXT))
        return 0;
    root_saved = file_exists(root_backup) || is_directory(root_backup);
    app_saved = file_exists(app_backup) || is_directory(app_backup);
    if (root_saved && app_saved) return 0; /* ambiguous: never guess */
    use_root = root_saved || (!app_saved &&
               (file_exists(root_target) || is_directory(root_target)));
    strcpy(target, use_root ? root_target : app_target);
    strcpy(backup, use_root ? root_backup : app_backup);
    return 1;
}

static int install_translation(const char *game, const char *app, const char *patch_src,
                               const char *help_src[2])
{
    char patch[PATH_CAP], target[2][PATH_CAP], backup[2][PATH_CAP];
    int i, backed[2] = {0, 0}, patched = 0;
    if (!join(patch, sizeof patch, app, PATCH_NAME) ||
        file_exists(patch) || is_directory(patch)) return 0;
    for (i = 0; i < 2; i++) {
        if (!help_paths(game, app, i, target[i], backup[i])) return 0;
        if (help_src[i] && file_exists(help_src[i]) &&
            (is_directory(target[i]) || file_exists(backup[i]) || is_directory(backup[i])))
            return 0;
    }
    for (i = 0; i < 2; i++) {
        if (!help_src[i] || !file_exists(help_src[i]) || !file_exists(target[i])) continue;
        if (!copy_file(target[i], backup[i])) goto failed;
        backed[i] = 1;
        if (!copy_file(help_src[i], target[i])) goto failed;
    }
    if (!copy_file(patch_src, patch)) goto failed;
    patched = 1;
    if (!change_classpath(app, 1)) goto failed;
    return 1;
failed:
    if (patched) (void)remove(patch);
    for (i = 0; i < 2; i++)
        if (backed[i] && copy_file(backup[i], target[i]))
            (void)remove(backup[i]);
    return 0;
}

static int rollback_translation(const char *game, const char *app)
{
    char patch[PATH_CAP], target[2][PATH_CAP], backup[2][PATH_CAP];
    int i;
    if (!join(patch, sizeof patch, app, PATCH_NAME)) return 0;
    for (i = 0; i < 2; i++)
        if (!help_paths(game, app, i, target[i], backup[i]) || is_directory(backup[i]) ||
            (file_exists(backup[i]) && is_directory(target[i])))
            return 0;
    for (i = 0; i < 2; i++)
        if (file_exists(backup[i]) && !copy_file(backup[i], target[i]))
            return 0;
    /* Keep the active marker until help backups are cleaned up. */
    for (i = 0; i < 2; i++)
        if (file_exists(backup[i]) && remove(backup[i]) != 0) return 0;
    if (!change_classpath(app, 0)) return 0;
    if (file_exists(patch) && remove(patch) != 0) return 0;
    return 1;
}

static void notify(const char *text);
static int confirm(const char *text);
static void fail(const char *text);

typedef struct {
    char path[MAX_HITS][PATH_CAP];
    int count;
} Candidates;

/* Имя JAR игры: SemiSim.jar или SemiSim-<версия>.jar.
 * Наш пакет ru-patch.jar и собранный SemiSim-<версия>-ru.jar не считаются. */
static int is_game_jar_name(const char *name)
{
    size_t len = strlen(name);
    if (len <= 7 || strncmp(name, GAME_JAR_PREFIX, 7) != 0)
        return 0;
    if (strcmp(name + len - 4, ".jar") != 0)
        return 0;
    if (len >= 14 && strcmp(name + len - 7, "-ru.jar") == 0)
        return 0;
    return 1;
}

/* Версия из имени SemiSim-<версия>.jar; для SemiSim.jar версии в имени нет. */
static int version_from_jar(const char *name, char *out, size_t n)
{
    const char *start, *end;
    size_t len;
    if (strncmp(name, GAME_JAR_PREFIX "-", 8) != 0)
        return 0;
    start = name + 8;
    end = name + strlen(name) - 4;
    len = (size_t)(end - start);
    if (len == 0 || len >= n)
        return 0;
    memcpy(out, start, len);
    out[len] = 0;
    return 1;
}

typedef struct {
    int jars;                 /* сколько JAR игры нашлось в каталоге приложения */
    int present;              /* есть ли признаки игры в каталоге приложения */
    char jar[MAX_JAR_NAME];   /* имя первого JAR игры */
    char second[MAX_JAR_NAME];/* имя второго JAR, чтобы заметить неоднозначность */
} AppInfo;

static void note_jar(AppInfo *info, const char *name)
{
    if (strlen(name) >= sizeof info->jar) { info->jars = 2; return; }
    if (info->jars == 0)
        strcpy(info->jar, name);
    else if (info->jars == 1)
        strcpy(info->second, name);
    info->jars++;
}

/* Inspect an individual app directory. */
static void inspect_app_dir(const char *app, AppInfo *info)
{
    char cfg[PATH_CAP], xml[PATH_CAP];
    memset(info, 0, sizeof *info);
    if (!is_directory(app) ||
        !join(cfg, sizeof cfg, app, CFG_NAME) || !join(xml, sizeof xml, app, JPACKAGE_XML))
        return;
    if (file_exists(cfg) || file_exists(xml))
        info->present = 1;
#ifdef _WIN32
    {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        char pattern[PATH_CAP], name[PATH_CAP];
        wchar_t wide[PATH_CAP];
        if (!join(pattern, sizeof pattern, app, "*") || !wide_path(pattern, wide, PATH_CAP)) return;
        h = FindFirstFileW(wide, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (utf8_path(fd.cFileName, name, PATH_CAP) && is_game_jar_name(name))
                    note_jar(info, name);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
#else
    {
        DIR *d = opendir(app);
        struct dirent *entry;
        if (d) {
            while ((entry = readdir(d)) != NULL) {
                char path[PATH_CAP];
                if (is_game_jar_name(entry->d_name) &&
                    join(path, sizeof path, app, entry->d_name) && file_exists(path))
                    note_jar(info, entry->d_name);
            }
            closedir(d);
        }
    }
#endif
    if (info->jars > 0)
        info->present = 1;
}

/* Windows jpackage layout app/; Linux lib/app/. Never pick an
 * arbitrary one if both layouts contain game markers. */
static int locate_app(const char *game, char *app, AppInfo *info)
{
    const char *layouts[] = {"app", "lib/app"};
    int i, found = 0;
    for (i = 0; i < 2; i++) {
        char candidate[PATH_CAP];
        AppInfo current;
        if (!join(candidate, sizeof candidate, game, layouts[i])) continue;
        inspect_app_dir(candidate, &current);
        if (!current.present) continue;
        if (found) return -1;
        strcpy(app, candidate);
        *info = current;
        found = 1;
    }
    return found;
}

/* Версия из .jpackage.xml в выбранном каталоге: атрибут app-version="x" или
 * элемент <app-version>x</app-version>. Формат не важен, важен текст версии. */
static int version_from_jpackage(const char *app, char *out, size_t n)
{
    char path[PATH_CAP], buf[16384];
    FILE *f;
    size_t got, len;
    char *p, *start, *end;

    if (!join(path, sizeof path, app, JPACKAGE_XML)) return 0;
    f = fopen(path, "rb");
    if (!f)
        return 0;
    got = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[got] = 0;
    p = strstr(buf, "app-version");
    if (!p)
        return 0;
    p += strlen("app-version");
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p == '=')
        p++;
    else if (*p != '>')
        return 0;
    while (*p == ' ' || *p == '\t' || *p == '"' || *p == '\'')
        p++;
    if (*p == '>') {
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
    }
    start = p;
    while (*p && strchr("0123456789abcdefghijklmnopqrstuvwxyz"
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ._+-", *p) != NULL)
        p++;
    end = p;
    len = (size_t)(end - start);
    if (len == 0 || len >= n)
        return 0;
    memcpy(out, start, len);
    out[len] = 0;
    return 1;
}

enum {
    GAME_NONE = 0,        /* в папке нет игры */
    GAME_VERSION_OK,      /* версия определена */
    GAME_VERSION_UNKNOWN  /* игра есть, версию определить нельзя */
};

/* Определить фактические версию и JAR игры в папке.
 * Возвращает GAME_NONE, GAME_VERSION_OK или GAME_VERSION_UNKNOWN. */
static int detect_game(const char *game, char *app, char *version, size_t vn,
                       char *jar, size_t jn)
{
    AppInfo info;
    char found[MAX_VERSION];

    if (version && vn)
        version[0] = 0;
    if (jar && jn)
        jar[0] = 0;
    {
        int located = locate_app(game, app, &info);
        if (located < 0) return GAME_VERSION_UNKNOWN;
        if (!located) return GAME_NONE;
    }
    if (info.jars != 1)
        return GAME_VERSION_UNKNOWN;   /* два JAR игры — непонятно, какой основной */
    if (info.jars == 1) {
        if (jar && jn)
            snprintf(jar, jn, "%s", info.jar);
        if (version_from_jar(info.jar, found, sizeof found)) {
            char xml[MAX_VERSION];
            if (version_from_jpackage(app, xml, sizeof xml) && strcmp(found, xml))
                return GAME_VERSION_UNKNOWN;
            if (version && vn)
                snprintf(version, vn, "%s", found);
            return GAME_VERSION_OK;
        }
    }
    /* JAR без версии в имени: смотрим .jpackage.xml. */
    if (version_from_jpackage(app, found, sizeof found)) {
        if (version && vn)
            snprintf(version, vn, "%s", found);
        return GAME_VERSION_OK;
    }
    return GAME_VERSION_UNKNOWN;
}

static int usable_cfg(const char *app, const char *jar)
{
    char path[PATH_CAP], line[4096];
    FILE *cfg;
    int seen = 0, conflict = 0;
    if (!join(path, sizeof path, app, CFG_NAME) ||
        !(cfg = fopen(path, "rb"))) return 0;
    while (fgets(line, sizeof line, cfg)) {
        const char *name, *sep, *value;
        if (strncmp(line, "app.classpath=", 14) || is_patch_line(line)) continue;
        seen = 1;
        if (!jar) continue;
        line[strcspn(line, "\r\n")] = 0;
        value = line + 14;
        name = strrchr(value, '/');
        sep = strrchr(value, '\\');
        if (sep && (!name || sep > name)) name = sep;
        name = name ? name + 1 : value;
        if (!strncmp(name, "SemiSim-", 8) && is_game_jar_name(name) && strcmp(name, jar))
            conflict = 1;
    }
    if (ferror(cfg)) seen = 0;
    fclose(cfg);
    return seen && !conflict;
}

/* Discovery is deliberately broader than version eligibility. Users must
 * be able to select a discovered unsupported copy and receive the diagnosis. */
static int valid_game(const char *dir)
{
    AppInfo info;
    char app[PATH_CAP];
    int located;
    if (strlen(dir) >= PATH_CAP - 128 || !is_directory(dir)) return 0;
    located = locate_app(dir, app, &info);
    return located < 0 || (located > 0 && usable_cfg(app, NULL));
}

static int validate_version(const char *game, char *app)
{
    char version[MAX_VERSION], jar[MAX_JAR_NAME], message[TEXT_CAP];
    int st = detect_game(game, app, version, sizeof version, jar, sizeof jar);
    if (st == GAME_NONE) {
        snprintf(message, sizeof message, "Игра SemiSim не найдена в папке:\n%s\n"
                 "Поддерживаемая версия: " SUPPORTED_VERSION, game);
        fail(message);
        return EXIT_NO_GAME;
    }
    if (st == GAME_VERSION_UNKNOWN) {
        snprintf(message, sizeof message, "Не удалось определить версию SemiSim в папке:\n%s\n"
                 "Поддерживаемая версия: " SUPPORTED_VERSION ". Файлы не изменены.", game);
        fail(message);
        return EXIT_UNKNOWN_VER;
    }
    if (strcmp(version, SUPPORTED_VERSION)) {
        snprintf(message, sizeof message, "Версия игры %s не совместима. Поддерживаемая версия: %s.\n"
                 "Найдено: %s\nФайлы не изменены.", version, SUPPORTED_VERSION, game);
        fail(message);
        return EXIT_BAD_VER;
    }
    if (!usable_cfg(app, jar)) {
        fail("Некорректный CFG: нет classpath или он противоречит найденному JAR. Файлы не изменены.");
        return EXIT_UNKNOWN_VER;
    }
    fprintf(stderr, "Версия игры: %s (поддерживаемая); каталог приложения: %s\n", version, app);
    return 0;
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
        if (!canonical_path(explicit_path, out)) {
            fail("Игра SemiSim не найдена по указанному пути. Поддерживаемая версия: " SUPPORTED_VERSION);
            return -EXIT_NO_GAME;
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
            fail("Эта папка больше не содержит поддерживаемую версию SemiSim 2.2.1.");
        } else if (choice != IDNO) return 0;
    }
    for (;;) {
        if (!folder_dialog(selected)) return 0;
        if (canonical_path(selected, out) && valid_game(out)) return 1;
        fail("Выбранная папка не содержит JAR и CFG поддерживаемой версии SemiSim 2.2.1. Выберите другую папку или отмените.");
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
        if (!fgets(line, sizeof line, stdin)) return hits.count ? 0 : -EXIT_NO_GAME;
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
        fail("Выбранная папка не содержит JAR и CFG поддерживаемой версии SemiSim 2.2.1.");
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

/* 0: standalone build without payload, -1: corrupt/unreadable payload.
 * Files created only after confirmation, exclusively, and only known names. */
static int extract_payload(const char *base)
{
    char self[PATH_CAP], path[PATH_CAP], magic[PAYLOAD_MAGIC_LEN];
    const char *names[] = {PATCH_NAME, "README.html", "examples.html"};
    FILE *in, *entry;
    int count, i;
    char tail[PAYLOAD_TAIL_LEN];
    long long offset;
    long end;
    if (!self_path(self, sizeof self)) return -1;
    in = fopen(self, "rb");
    if (!in) return -1;
    if (fseek(in, 0, SEEK_END) != 0 || (end = ftell(in)) < PAYLOAD_TAIL_LEN + 8 ||
        fseek(in, -(long)(PAYLOAD_TAIL_LEN + 8), SEEK_END) != 0 ||
        fread(tail, 1, PAYLOAD_TAIL_LEN, in) != PAYLOAD_TAIL_LEN) goto bad;
    if (memcmp(tail, PAYLOAD_TAIL, PAYLOAD_TAIL_LEN) != 0) {
        fclose(in);
        return 0;
    }
    if (fread(&offset, sizeof offset, 1, in) != 1 || offset <= 0 ||
        offset >= end - PAYLOAD_TAIL_LEN - 8 ||
        fseek(in, (long)offset, SEEK_SET) != 0 ||
        fread(magic, 1, PAYLOAD_MAGIC_LEN, in) != PAYLOAD_MAGIC_LEN ||
        memcmp(magic, PAYLOAD_MAGIC, PAYLOAD_MAGIC_LEN) != 0 ||
        fread(&count, sizeof count, 1, in) != 1 || count <= 0 || count > 3) goto bad;
    for (i = 0; i < count; i++) {
        char name[ENTRY_NAME_LEN], filename[ENTRY_NAME_LEN + 32], buf[65536];
        int left, ok = 1;
        if (fread(name, 1, ENTRY_NAME_LEN, in) != ENTRY_NAME_LEN ||
            !memchr(name, 0, sizeof name) || strcmp(name, names[i]) != 0 ||
            fread(&left, sizeof left, 1, in) != 1 || left <= 0 || left > 2 * 1024 * 1024)
            goto bad;
        snprintf(filename, sizeof filename, ".semisim_payload_%d_%s", i, names[i]);
        if (!join(path, sizeof path, base, filename)) goto bad;
        entry = fopen(path, "wbx");
        if (!entry) goto bad;
        strcpy(temp_payload[i], path);
        while (left > 0) {
            size_t want = left < (int)sizeof buf ? (size_t)left : sizeof buf;
            if (fread(buf, 1, want, in) != want || fwrite(buf, 1, want, entry) != want) {
                ok = 0;
                break;
            }
            left -= (int)want;
        }
        if (fclose(entry) != 0) ok = 0;
        if (!ok) goto bad;
    }
    if (ftell(in) != end - PAYLOAD_TAIL_LEN - 8) goto bad;
    fclose(in);
    return count;
bad:
    fclose(in);
    cleanup_temp();
    return -1;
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
    char src[PATH_CAP], app[PATH_CAP], checked_app[PATH_CAP];
    char text[TEXT_CAP];
    char fallback_help[2][PATH_CAP];
    const char *help_src[2] = {NULL, NULL};
    const char *explicit_path = argc > 1 ? argv[1] : NULL;
    int embedded, selected, active;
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
        return selected < 0 ? -selected : 0;
    }
    fprintf(stderr, "Папка игры: %s\n", game);
    { int rc = validate_version(game, app); if (rc) return rc; }

    /* Only the selected CFG decides whether a translation is active. */
    active = patch_in_classpath(app);
    if (active < 0) { fail("Не удалось прочитать classpath."); return 1; }
    if (active) {
        snprintf(text, sizeof text,
                 "Русский перевод уже установлен в эту копию игры.\n"
                 "Вернуть английский оригинал?\n\n%s", game);
        if (confirm(text)) {
            { int rc = validate_version(game, checked_app); if (rc) return rc;
                if (!same_path(app, checked_app) || patch_in_classpath(app) != active) {
                    fail("Папка или classpath изменились после выбора. Файлы не изменены.");
                    return 1;
                }
            }
            if (!rollback_translation(game, app)) {
                fail("Не удалось полностью отменить перевод. Резервные копии сохранены, если восстановление не удалось.");
                return 1;
            }
            notify("Русский перевод отключён. Конфигурация и сохранённая справка восстановлены.");
            return 0;
        }
        fprintf(stderr, "Отменено — ничего не изменено.\n");
        return 0;
    }

    snprintf(text, sizeof text,
             "Установить русский перевод для SemiSim " SUPPORTED_VERSION " в:\n%s\n\n"
             "Оригинальный JAR не изменяется: рядом появится файл " PATCH_NAME "\n"
             "и он будет прописан первым в classpath.\n"
             "Исходная справка сохранится с расширением .orig", game);
    if (!confirm(text)) {
        fprintf(stderr, "Отменено — ничего не изменено.\n");
        return 0;
    }

    /* Подтверждение уже получено. До него не создаём даже временные файлы. */
    { int rc = validate_version(game, checked_app); if (rc) return rc;
        if (!same_path(app, checked_app) || patch_in_classpath(app) != active) {
            fail("Папка или classpath изменились после выбора. Файлы не изменены.");
            return 1;
        }
    }
    atexit(cleanup_temp);
    embedded = extract_payload(base);
    if (embedded < 0) {
        fail("Встроенный пакет повреждён или недоступны временные файлы.");
        return 1;
    }
    if (embedded > 0) {
        snprintf(src, sizeof src, "%s", temp_payload[0]);
        help_src[0] = embedded > 1 ? temp_payload[1] : NULL;
        help_src[1] = embedded > 2 ? temp_payload[2] : NULL;
    } else {
        if (!join(src, sizeof src, base, PAYLOAD_JAR)) return 1;
    }
    if (!file_exists(src)) {
        fail("Рядом с установщиком нет пакета перевода payload/" PATCH_NAME ".");
        return 1;
    }

    if (!help_src[0] && join(fallback_help[0], PATH_CAP, base, PAYLOAD_H1))
        help_src[0] = fallback_help[0];
    if (!help_src[1] && join(fallback_help[1], PATH_CAP, base, PAYLOAD_H2))
        help_src[1] = fallback_help[1];
    if (!install_translation(game, app, src, help_src)) {
        fail("Не удалось установить перевод. Проверьте права записи и резервные копии.");
        return 1;
    }
    cleanup_temp();

    snprintf(text, sizeof text,
             "Готово.\n\n"
             "Теперь запускайте SemiSim из Steam — интерфейс будет на русском.\n\n"
             "Оригинальный JAR не изменялся.\n\n"
             "Вернуть английский: запустите установщик ещё раз.");
    notify(text);
    return 0;
}
