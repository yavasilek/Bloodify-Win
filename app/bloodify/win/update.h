// The Blood UI owns the state machine. The Windows helper gets just two pipes,
// this process ID and the language. No URL, destination or shell commands.
static HANDLE update_in, update_out;
static bool update_failed;
static char update_line[128];
static size_t update_used;

static void update_disconnect(void) {
    if (update_in) CloseHandle(update_in);
    if (update_out) CloseHandle(update_out);
    update_in = update_out = NULL;
    update_used = 0;
    update_failed = false;
}

#define WIDE_(s) L##s
#define WIDE(s) WIDE_(s)
static bool update_connect(bool russian) {
    wchar_t path[MAX_PATH], args[MAX_PATH + 64];
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path) || !PathRemoveFileSpecW(path)) return false;
    if (!PathAppendW(path, L"bin\\Updater-" WIDE(VERSION) WIDE(WIN_SUFFIX) L".exe")) return false;
    if (_snwprintf_s(args, ARRAYSIZE(args), _TRUNCATE, L"\"%ls\" %lu %ls", path,
                     GetCurrentProcessId(), russian ? L"ru" : L"en") < 0) return false;

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE input = NULL, output = NULL;
    STARTUPINFOEXW info = { 0 };
    PROCESS_INFORMATION pi = { 0 };
    bool ok = false, initialized = false;
    SIZE_T bytes = 0;
    if (!CreatePipe(&input, &update_in, &sa, 0) || !SetHandleInformation(update_in, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&update_out, &output, &sa, 0) || !SetHandleInformation(update_out, HANDLE_FLAG_INHERIT, 0)) goto done;
    info.StartupInfo.cb = sizeof info;
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = input;
    info.StartupInfo.hStdOutput = info.StartupInfo.hStdError = output;
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    info.lpAttributeList = malloc(bytes);
    if (!info.lpAttributeList || !InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &bytes)) goto done;
    initialized = true;
    HANDLE handles[2] = { input, output };
    if (!UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles, sizeof handles, NULL, NULL)) goto done;
    ok = CreateProcessW(path, args, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                        NULL, NULL, &info.StartupInfo, &pi) != 0;
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
done:
    if (initialized) DeleteProcThreadAttributeList(info.lpAttributeList);
    free(info.lpAttributeList);
    if (input) CloseHandle(input);
    if (output) CloseHandle(output);
    return ok;
}
#undef WIDE
#undef WIDE_

void bl_update_send(int32_t action, int32_t russian) {
    if (action == 0 || action == 1) update_disconnect();
    if (!action) return;
    if (action == 1) {
        if (update_connect(russian != 0)) return;
    } else if (update_in && (action == 2 || action == 3)) {
        const char *cmd = action == 2 ? "download\n" : "install\n";
        DWORD sent = 0;
        if (WriteFile(update_in, cmd, (DWORD)strlen(cmd), &sent, NULL) && sent == strlen(cmd)) return;
    }
    update_disconnect();
    update_failed = true;
}

// No network I/O on the window thread. Each short response is one ASCII line.
uint64_t bl_update_read(uint8_t *out, size_t room) {
    if (update_failed) goto failure;
    if (!update_out) return 0;
    DWORD available = 0;
    if (!PeekNamedPipe(update_out, NULL, 0, NULL, &available, NULL)) goto failure;
    while (available--) {
        DWORD got = 0;
        char c;
        if (!ReadFile(update_out, &c, 1, &got, NULL) || !got) goto failure;
        if (c == '\r') continue;
        if (c == '\n') {
            size_t n = update_used;
            if (!n || n > room) goto failure;
            memcpy(out, update_line, n);
            update_used = 0;
            return n;
        }
        if (c < 32 || c > 126 || update_used >= sizeof update_line) goto failure;
        update_line[update_used++] = c;
    }
    return 0;
failure:
    update_disconnect();
    return give(L"failed", out, room);
}
