/* Local E2E harness: plan -> real pandoc spawn -> result render.
 * Environment-dependent by design; skips gracefully when pandoc is not
 * installed.  Run via scripts/run_e2e.ps1 (starts mock for e2e_x3 too). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "np_docconv.h"

static bool real_run(const char *const *argv, int argc,
                     char *out, size_t cap, int *exit_code, void *user)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmd[2048];
    DWORD i, n;
    (void)argc; (void)user;

    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(wr, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr; si.hStdError = wr;
    ZeroMemory(&pi, sizeof pi);
    /* argv[0] is a quoted exe path; build a plain command line */
    cmd[0] = '\0';
    for (i = 0; i < (DWORD)argc; i++) {
        strncat(cmd, "\"", sizeof cmd - strlen(cmd) - 1);
        strncat(cmd, argv[i], sizeof cmd - strlen(cmd) - 1);
        strncat(cmd, "\" ", sizeof cmd - strlen(cmd) - 1);
    }
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        return false;
    }
    CloseHandle(wr);
    n = 0;
    DWORD avail;
    while (WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT) {
        while (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail &&
               n + 1 < cap) {
            DWORD got;
            if (!ReadFile(rd, out + n, (DWORD)(cap - n - 1), &got, NULL) || !got)
                break;
            n += got; out[n] = '\0';
        }
    }
    while (n + 1 < cap) {
        DWORD got;
        if (!ReadFile(rd, out + n, (DWORD)(cap - n - 1), &got, NULL) || !got)
            break;
        n += got; out[n] = '\0';
    }
    out[n] = '\0';
    GetExitCodeProcess(pi.hProcess, exit_code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(rd);
    return true;
}

int main(void)
{
    np_dcv_registry_t r;
    np_dcv_result_t res;
    np_dcv_status_t st;
    char note[256], render[2048];
    int fails = 0;

    /* pandoc 定位：环境变量 PANDOC_EXE 优先，其次 PATH 搜索，最后本机常见目录。 */
    char pandoc_buf[MAX_PATH];
    const char *pandoc = NULL;
    const char *env = getenv("PANDOC_EXE");
    if (env && *env && GetFileAttributesA(env) != INVALID_FILE_ATTRIBUTES) {
        pandoc = env;
    } else if (SearchPathA(NULL, "pandoc", ".exe", sizeof pandoc_buf,
                           pandoc_buf, NULL) > 0) {
        pandoc = pandoc_buf;
    } else {
        char localapp[MAX_PATH];
        if (GetEnvironmentVariableA("LOCALAPPDATA", localapp, sizeof localapp) > 0)
            _snprintf(pandoc_buf, sizeof pandoc_buf, "%s\\Pandoc\\pandoc.exe", localapp);
        else
            _snprintf(pandoc_buf, sizeof pandoc_buf, "C:\\Program Files\\Pandoc\\pandoc.exe");
        if (GetFileAttributesA(pandoc_buf) != INVALID_FILE_ATTRIBUTES)
            pandoc = pandoc_buf;
    }
    if (!pandoc) {
        printf("SKIP: pandoc not installed (set PANDOC_EXE to override)\n");
        return 0;
    }
    np_dcv_registry_init(&r);
    if (!np_dcv_set_exe(&r, "pandoc", pandoc, "3.14")) { puts("FAIL set_exe"); return 1; }
    if (!np_dcv_enable(&r, "pandoc", true))            { puts("FAIL enable");  return 1; }

    /* case 1: md -> docx (the real target of the GUI E2E) */
    DeleteFileA("docconv_out.docx");
    memset(&res, 0, sizeof res);
    st = np_dcv_plan(&r, "docconv_test.md", NP_DCV_FMT_DOCX, "docconv_out.docx",
                     "pandoc", &res.job, note, sizeof note);
    if (st != NP_DCV_OK) { printf("FAIL plan md->docx: %s\n", np_dcv_status_name(st)); return 1; }
    printf("plan ok: ");
    for (int i = 0; i < res.job.argc; i++) printf("[%s] ", res.job.argv[i]);
    printf("\n");
    st = np_dcv_run(&res.job, real_run, NULL, &res);
    (void)np_dcv_render(&res, render, sizeof render);
    printf("run: %s exit=%d\n", np_dcv_status_name(st), res.exit_code);
    if (st != NP_DCV_OK) fails++;
    if (GetFileAttributesA("docconv_out.docx") == INVALID_FILE_ATTRIBUTES) {
        puts("FAIL: docx artifact missing"); fails++;
    } else {
        WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA("docconv_out.docx", &fd);
        printf("artifact: docconv_out.docx %lu bytes\n", fd.nFileSizeLow);
        FindClose(h);
    }

    /* case 2: md -> txt must expand to --to=plain */
    DeleteFileA("docconv_out.txt");
    memset(&res, 0, sizeof res);
    st = np_dcv_plan(&r, "docconv_test.md", NP_DCV_FMT_TXT, "docconv_out.txt",
                     "pandoc", &res.job, note, sizeof note);
    if (st != NP_DCV_OK || strcmp(res.job.argv[2], "--to=plain") != 0) {
        printf("FAIL plan md->txt: %s argv2=%s\n", np_dcv_status_name(st),
               res.job.argv[2]); fails++;
    } else {
        st = np_dcv_run(&res.job, real_run, NULL, &res);
        printf("run md->txt: %s exit=%d\n", np_dcv_status_name(st), res.exit_code);
        if (st != NP_DCV_OK) fails++;
        else if (GetFileAttributesA("docconv_out.txt") == INVALID_FILE_ATTRIBUTES) {
            puts("FAIL: txt artifact missing"); fails++;
        }
    }

    /* case 3: txt input via pandoc must be rejected fail-closed */
    st = np_dcv_plan(&r, "docconv_out.txt", NP_DCV_FMT_DOCX, "docconv_rt.docx",
                     "pandoc", &res.job, note, sizeof note);
    printf("txt->docx via pandoc: %s (expect UNSUPPORTED)\n", np_dcv_status_name(st));
    if (st != NP_DCV_UNSUPPORTED) fails++;

    printf(fails ? "E2E FAIL (%d)\n" : "E2E ALL PASS\n", fails);
    return fails ? 1 : 0;
}
