#define NOB_IMPLEMENTATION
#include "thirdparty/nob.h"

#include <fcntl.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

const char* PLATFORM_H_SOURCE = 
"#if defined(_WIN32)\n"
"    #if defined(__x86_64__) || defined(_M_X64)\n"
"        #include \"windows_x86_64.h\"\n"
"    #elif defined(__i386) || defined(_M_IX86)\n"
"        #include \"windows_x86.h\"\n"
"    #elif defined(__aarch64__)\n"
"        #include \"windows_aarch64.h\"\n"
"    #elif defined(__arm__)\n"
"        #include \"windows_arm.h\"\n"
"    #endif\n"
"#elif defined(__linux__)\n"
"    #if defined(__x86_64__) || defined(_M_X64)\n"
"        #include \"linux_x86_64.h\"\n"
"    #elif defined(__i386) || defined(_M_IX86)\n"
"        #include \"linux_x86.h\"\n"
"    #elif defined(__aarch64__)\n"
"        #include \"linux_aarch64.h\"\n"
"    #elif defined(__arm__)\n"
"        #include \"linux_arm.h\"\n"
"    #endif\n"
"#elif defined(__APPLE__)\n"
"    #if defined(__x86_64__) || defined(_M_X64)\n"
"        #include \"macos_x86_64.h\"\n"
"    #elif defined(__i386) || defined(_M_IX86)\n"
"        #include \"macos_x86.h\"\n"
"    #elif defined(__aarch64__)\n"
"        #include \"macos_aarch64.h\"\n"
"    #elif defined(__arm__)\n"
"        #include \"macos_arm.h\"\n"
"    #endif\n"
"#endif\n";

static bool generate_watcher_bytes(const char* input_path, const char* output_path) {
    Nob_String_Builder input = {0};
    Nob_String_Builder out   = {0};
    bool ok = false;

    if (!nob_read_entire_file(input_path, &input)) {
        nob_log(NOB_ERROR, "Failed to read '%s'", input_path);
        goto cleanup;
    }

    nob_sb_append_cstr(&out, "#ifndef PERSEPHONE_WATCHER_BYTES_H\n");
    nob_sb_append_cstr(&out, "#define PERSEPHONE_WATCHER_BYTES_H\n\n");
    nob_sb_append_cstr(&out, "#include <stddef.h>\n");
    nob_sb_append_cstr(&out, "#include <stdint.h>\n");
    nob_sb_append_cstr(&out, "\n/* Watcher binary bytes, generated from watcher.c at " __DATE__ " " __TIME__ " */\n\n");
    nob_sb_append_cstr(&out, "static const uint8_t WATCHER_BYTES[] = {\n");

    const size_t bytes_per_line = 20;
    for (size_t i = 0; i < input.count; ++i) {
        if (i % bytes_per_line == 0) {
            nob_sb_append_cstr(&out, "    ");
        }

        char tmp[8];
        snprintf(tmp, sizeof(tmp), "0x%02X", (unsigned char)input.items[i]);
        nob_sb_append_cstr(&out, tmp);

        if (i + 1 < input.count) {
            nob_sb_append_cstr(&out, ",");
        }

        if ((i + 1) % bytes_per_line == 0 || i + 1 == input.count) {
            nob_sb_append_cstr(&out, "\n");
        } else {
            nob_sb_append_cstr(&out, " ");
        }
    }

    nob_sb_append_cstr(&out, "};\n\n");
    nob_sb_append_cstr(&out, "static const size_t WATCHER_BYTES_LEN = sizeof(WATCHER_BYTES);\n\n");
    nob_sb_append_cstr(&out, "#endif /* PERSEPHONE_WATCHER_BYTES_H */\n");

    if (!nob_write_entire_file(output_path, out.items, out.count)) {
        nob_log(NOB_ERROR, "Failed to write '%s'", output_path);
        goto cleanup;
    }

    nob_log(NOB_INFO, "Generated %s (%zu bytes)", output_path, input.count);
    ok = true;

cleanup:
    nob_sb_free(input);
    nob_sb_free(out);
    return ok;
}

static int g_pass = 0;
static int g_fail = 0;

static void check(const char* name, long expected, long actual) {
    if (expected == actual) {
        nob_log(NOB_INFO, "PASS %s", name);
        g_pass++;
    } else {
        nob_log(NOB_ERROR, "FAIL %s: expected %ld, got %ld", name, expected, actual);
        g_fail++;
    }
}

static void settle(void) {
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000000L };
    nanosleep(&ts, NULL);
}

static int run_capture(const char* exe, const char* arg, Nob_String_Builder* out) {
    int fds[2];
    if (pipe(fds) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }

    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }

        char* argv[] = { (char*)exe, (char*)arg, NULL };
        execv(exe, argv);
        _exit(127);
    }

    close(fds[1]);
    char buf[512];
    ssize_t n;
    while ((n = read(fds[0], buf, sizeof(buf))) > 0) {
        nob_sb_append_buf(out, buf, (size_t)n);
    }
    close(fds[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 128 + WTERMSIG(status);
}

static int run_exit(const char* exe, const char* arg) {
    Nob_String_Builder out = {0};
    int code = run_capture(exe, arg, &out);
    nob_sb_free(out);
    return code;
}

static long run_value(const char* exe, const char* arg) {
    Nob_String_Builder out = {0};
    run_capture(exe, arg, &out);
    nob_sb_append_buf(&out, "", 1);

    long v = -1;
    const char *p = strstr(out.items, "run: ");
    if (p) v = strtol(p + 5, NULL, 10);

    nob_sb_free(out);
    return v;
}

static const struct {
    const char *name;
    int enabled;
} g_tests[] = {
    { "tests/00_basic",        1 },
    { "tests/01_exit_code",    1 },
    { "tests/02_segfault",     1 },
    { "tests/03_flag_exit",    1 },
    { "tests/04_unknown_flag", 1 },
    { "tests/05_too_big",      1 },
};

static int run_tests(void) {
    const size_t ntests = sizeof(g_tests) / sizeof(g_tests[0]);

    for (size_t i = 0; i < ntests; i++) {
        if (!g_tests[i].enabled) continue;

        char src[256];
        snprintf(src, sizeof(src), "%s.c", g_tests[i].name);

        Cmd cmd = {0};
        cmd_append(&cmd, "gcc", "-O2", "-Wall", "-Wextra", "-static",
                   "-o", g_tests[i].name, src, "-D_GNU_SOURCE");
        if (!cmd_run(&cmd)) {
            nob_log(NOB_ERROR, "BUILD FAIL %s", g_tests[i].name);
            g_fail++;
        }
    }

    if (g_tests[0].enabled) {
        check("00 run1", 0, run_value("./tests/00_basic", NULL));
        settle();
        check("00 run2", 1, run_value("./tests/00_basic", NULL));
    }

    if (g_tests[1].enabled) {
        run_exit("./tests/01_exit_code", "0");
        settle();
        long v = run_value("./tests/01_exit_code", "3");
        settle();
        check("01 exit 3 wrote", v + 1, run_value("./tests/01_exit_code", "0"));
        v = run_value("./tests/01_exit_code", "0");
        settle();
        check("01 exit 0 kept state", v, run_value("./tests/01_exit_code", "0"));
    }

    if (g_tests[2].enabled) {
        run_exit("./tests/02_segfault", NULL);
        settle();
        long v = run_value("./tests/02_segfault", NULL);
        settle();
        run_exit("./tests/02_segfault", "crash");
        settle();
        check("02 crash kept state", v + 1, run_value("./tests/02_segfault", NULL));
    }

    if (g_tests[3].enabled) {
        run_exit("./tests/03_flag_exit", NULL);
        settle();
        long before = run_value("./tests/03_flag_exit", NULL);
        settle();
        check("03 exit flag kept state", before, run_value("./tests/03_flag_exit", NULL));
    }

    if (g_tests[4].enabled) {
        check("04 unknown flag", 0, run_exit("./tests/04_unknown_flag", NULL));
    }

    if (g_tests[5].enabled) {
        check("05 too big", 0, run_exit("./tests/05_too_big", NULL));
    }

    nob_log(NOB_INFO, "passed: %d  failed: %d", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    NOB_GO_REBUILD_URSELF(argc, argv);

    bool test = false;
    bool stub_for_all_platforms = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "test") == 0) {
            test = true;
        } else if (strcmp(argv[i], "--stub-platforms") == 0 || strcmp(argv[i], "-s") == 0) {
            stub_for_all_platforms = true;
        }
    }

    const char* os_name = NULL;
    const char* arch = NULL;
    #if defined(_WIN32)
        os_name = "windows";
    #elif defined(__linux__)
        os_name = "linux";
    #elif defined(__APPLE__)
        os_name = "macos";
    #else
        os_name = "unknown";
    #endif

    #if defined(__x86_64__) || defined(_M_X64)
        arch = "x86_64";
    #elif defined(__i386) || defined(_M_IX86)
        arch = "x86";
    #elif defined(__aarch64__)
        arch = "aarch64";
    #elif defined(__arm__)
        arch = "arm";
    #else
        arch = "unknown";
    #endif

    if (stub_for_all_platforms) {
        nob_log(NOB_INFO, "Stubbing for all platforms");
        write_entire_file("watcher_bytes/windows_x86_64.h", "#error \"Watcher bytes are missing for windows_x86_64.\"", 54);
        write_entire_file("watcher_bytes/windows_x86.h", "#error \"Watcher bytes are missing for windows_x86.\"", 51);
        write_entire_file("watcher_bytes/windows_aarch64.h", "#error \"Watcher bytes are missing for windows_aarch64.\"", 55);
        write_entire_file("watcher_bytes/windows_arm.h", "#error \"Watcher bytes are missing for windows_arm.\"", 51);

        write_entire_file("watcher_bytes/linux_x86_64.h", "#error \"Watcher bytes are missing for linux_x86_64.\"", 52);
        write_entire_file("watcher_bytes/linux_x86.h", "#error \"Watcher bytes are missing for linux_x86.\"", 49);
        write_entire_file("watcher_bytes/linux_aarch64.h", "#error \"Watcher bytes are missing for linux_aarch64.\"", 53);
        write_entire_file("watcher_bytes/linux_arm.h", "#error \"Watcher bytes are missing for linux_arm.\"", 49);

        write_entire_file("watcher_bytes/macos_x86_64.h", "#error \"Watcher bytes are missing for macos_x86_64.\"", 52);
        write_entire_file("watcher_bytes/macos_x86.h", "#error \"Watcher bytes are missing for macos_x86.\"", 49);
        write_entire_file("watcher_bytes/macos_aarch64.h", "#error \"Watcher bytes are missing for macos_aarch64.\"", 53);
        write_entire_file("watcher_bytes/macos_arm.h", "#error \"Watcher bytes are missing for macos_arm.\"", 49);
    }

    Cmd cmd = {0};
    cmd_append(&cmd, "gcc", "-O2", "-Wall", "-Wextra", "-static", "-o", "watcher", "watcher.c");
    if (!cmd_run(&cmd)) {
        nob_log(NOB_ERROR, "Failed to build watcher");
        return 1;
    }

    if (!nob_mkdir_if_not_exists("watcher_bytes")) {
        return 1;
    }

    char output_file[256];
    snprintf(output_file, sizeof(output_file), "watcher_bytes/%s_%s.h", os_name, arch);

    if (!generate_watcher_bytes("watcher", output_file)) {
        nob_log(NOB_ERROR, "Failed to generate watcher bytes");
        return 1;
    }

    nob_write_entire_file("watcher_bytes/platform.h", PLATFORM_H_SOURCE, strlen(PLATFORM_H_SOURCE));

    if (test) {
        if (file_exists("watcher.log")) delete_file("watcher.log");
        return run_tests();
    }

    return 0;
}
