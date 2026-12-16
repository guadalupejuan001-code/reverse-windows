/* Local Windows named pipe (WinDbg) <-> loopback TCP (adb forward).
 * The transport is opaque: no framing, synthetic KD acknowledgements or replay.
 * Build: cl /O2 /W4 pipe_bridge.c ws2_32.lib advapi32.lib
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <winsock2.h>
#include <windows.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>

static const char pipe_name[] = "\\\\.\\pipe\\ReverseWindowsKD";
static HANDLE stop_event;

static BOOL WINAPI on_control(DWORD signal) {
    if (signal != CTRL_C_EVENT && signal != CTRL_BREAK_EVENT) return FALSE;
    SetEvent(stop_event);
    return TRUE;
}

/* A single local instance, accessible to the account which runs the bridge.
 * WinDbg may be elevated under that same account. */
static HANDLE create_private_pipe(void) {
    HANDLE token = NULL, pipe = INVALID_HANDLE_VALUE;
    TOKEN_USER *user = NULL;
    LPSTR sid = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, FALSE};
    char sddl[256];
    DWORD size = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) goto done;
    GetTokenInformation(token, TokenUser, NULL, 0, &size);
    user = (TOKEN_USER *)malloc(size);
    if (!user || !GetTokenInformation(token, TokenUser, user, size, &size)) goto done;
    if (!ConvertSidToStringSidA(user->User.Sid, &sid)) goto done;
    if (snprintf(sddl, sizeof(sddl), "D:P(A;;GA;;;%s)", sid) < 0) goto done;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl, SDDL_REVISION_1, &sd, NULL))
        goto done;
    sa.lpSecurityDescriptor = sd;
    pipe = CreateNamedPipeA(pipe_name,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 65536, 65536, 0, &sa);
done:
    if (pipe == INVALID_HANDLE_VALUE)
        fprintf(stderr, "No se pudo crear el canal local de WinDbg (Win32 %lu).\n", GetLastError());
    if (sd) LocalFree(sd);
    if (sid) LocalFree(sid);
    free(user);
    if (token) CloseHandle(token);
    return pipe;
}

static BOOL await_pipe(HANDLE pipe, OVERLAPPED *op, HANDLE cancel, DWORD *count) {
    HANDLE events[2] = {cancel, op->hEvent};
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe, op);
        /* Do not free the OVERLAPPED while Windows still owns the request. */
        GetOverlappedResult(pipe, op, count, TRUE);
        return FALSE;
    }
    return GetOverlappedResult(pipe, op, count, FALSE);
}

static BOOL accept_debugger(HANDLE pipe) {
    OVERLAPPED op = {0};
    DWORD count = 0;
    BOOL ok;
    op.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!op.hEvent) return FALSE;
    ok = ConnectNamedPipe(pipe, &op);
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) ok = TRUE;
        else if (err == ERROR_IO_PENDING) ok = await_pipe(pipe, &op, stop_event, &count);
    }
    CloseHandle(op.hEvent);
    return ok;
}

struct session {
    HANDLE pipe, cancel;
    SOCKET tcp;
};

static BOOL transfer_pipe(struct session *s, OVERLAPPED *op, int writing,
                          char *data, DWORD size, DWORD *count) {
    BOOL ok;
    if (WaitForSingleObject(s->cancel, 0) != WAIT_TIMEOUT) return FALSE;
    ResetEvent(op->hEvent);
    ok = writing ? WriteFile(s->pipe, data, size, count, op)
                 : ReadFile(s->pipe, data, size, count, op);
    if (!ok && GetLastError() == ERROR_IO_PENDING)
        ok = await_pipe(s->pipe, op, s->cancel, count);
    return ok && *count != 0;
}

static DWORD pump(struct session *s, int to_debugger) {
    char buffer[16384];
    OVERLAPPED op = {0};
    op.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!op.hEvent) return 1;
    while (WaitForSingleObject(s->cancel, 0) == WAIT_TIMEOUT) {
        DWORD size = 0, sent = 0;
        if (to_debugger) {
            int n = recv(s->tcp, buffer, (int)sizeof(buffer), 0);
            if (n <= 0) break;
            size = (DWORD)n;
        } else if (!transfer_pipe(s, &op, FALSE, buffer, sizeof(buffer), &size)) break;
        while (sent < size) {
            DWORD n = 0;
            if (to_debugger) {
                if (!transfer_pipe(s, &op, TRUE, buffer + sent, size - sent, &n)) goto done;
            } else {
                int n_sock = send(s->tcp, buffer + sent, (int)(size - sent), 0);
                if (n_sock <= 0) goto done;
                n = (DWORD)n_sock;
            }
            sent += n;
        }
    }
done:
    CloseHandle(op.hEvent);
    return 0;
}

static DWORD WINAPI to_pipe(LPVOID s) { return pump(s, TRUE); }
static DWORD WINAPI to_adb(LPVOID s) { return pump(s, FALSE); }

static void forward(HANDLE pipe, unsigned short port) {
    struct sockaddr_in addr = {0};
    struct session s;
    HANDLE waits[3] = {stop_event, NULL, NULL};
    BOOL delay = TRUE;
    s.pipe = pipe;
    s.tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s.tcp == INVALID_SOCKET) return;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (connect(s.tcp, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        fprintf(stderr, "El puerto ADB local no responde (Winsock %d).\n", WSAGetLastError());
        closesocket(s.tcp);
        return;
    }
    setsockopt(s.tcp, IPPROTO_TCP, TCP_NODELAY, (const char *)&delay, sizeof(delay));
    s.cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (s.cancel) {
        puts("Canal de bytes abierto. WinDbg confirma el enlace KD al mostrar el destino.");
        fflush(stdout);
        waits[1] = CreateThread(NULL, 0, to_pipe, &s, 0, NULL);
        waits[2] = CreateThread(NULL, 0, to_adb, &s, 0, NULL);
        if (waits[1] && waits[2]) WaitForMultipleObjects(3, waits, FALSE, INFINITE);
        SetEvent(s.cancel);
        shutdown(s.tcp, SD_BOTH);
        for (int i = 1; i <= 2; ++i) {
            if (waits[i]) {
                WaitForSingleObject(waits[i], INFINITE);
                CloseHandle(waits[i]);
            }
        }
        CloseHandle(s.cancel);
    }
    closesocket(s.tcp);
}

int main(int argc, char **argv) {
    char *end = NULL;
    unsigned long port = argc == 2 ? strtoul(argv[1], &end, 10) : 0;
    WSADATA wsa;
    HANDLE pipe;
    if (!port || port > 65535 || !end || *end) {
        fputs("Uso: reverse-kd-pipe.exe PUERTO_TCP_LOCAL_ADB\n", stderr);
        return 2;
    }
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 1;
    stop_event = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!stop_event || !SetConsoleCtrlHandler(on_control, TRUE)) return 1;
    pipe = create_private_pipe();
    if (pipe == INVALID_HANDLE_VALUE) return 1;
    printf("Canal listo: %s\n", pipe_name);
    fflush(stdout);
    while (WaitForSingleObject(stop_event, 0) == WAIT_TIMEOUT) {
        if (!accept_debugger(pipe)) break;
        forward(pipe, (unsigned short)port);
        DisconnectNamedPipe(pipe);
        if (WaitForSingleObject(stop_event, 300) == WAIT_TIMEOUT) {
            puts("Esperando reconexion de WinDbg.");
            fflush(stdout);
        }
    }
    CloseHandle(pipe);
    SetConsoleCtrlHandler(on_control, FALSE);
    CloseHandle(stop_event);
    WSACleanup();
    return 0;
}
