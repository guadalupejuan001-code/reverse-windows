/* Win32 end-to-end byte transport test, using a local TCP peer in place of ADB.
 * Run beside reverse-kd-pipe.exe, with no production bridge or WinDbg attached. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#define PAYLOAD 262147
static const char pipe_name[] = "\\\\.\\pipe\\ReverseWindowsKD";
struct stream { HANDLE pipe; SOCKET tcp; int seed; int from_pipe; };

static unsigned char sample(int seed, int pos) {
    return (unsigned char)(seed + pos * 31 + (pos / 256) * 41);
}

/* Different chunk sizes on each side exercise fragmentation and backpressure. */
static DWORD WINAPI write_stream(void *data) {
    struct stream *s = (struct stream *)data;
    unsigned char b[4003];
    for (int pos = 0; pos < PAYLOAD;) {
        int size = PAYLOAD - pos < (int)sizeof(b) ? PAYLOAD - pos : (int)sizeof(b);
        for (int i = 0; i < size; ++i) b[i] = sample(s->seed, pos + i);
        if (s->from_pipe) {
            DWORD count;
            if (!WriteFile(s->pipe, b, (DWORD)size, &count, NULL) || !count) return 1;
            pos += (int)count;
        } else {
            int count = send(s->tcp, (char *)b, size, 0);
            if (count <= 0) return 1;
            pos += count;
        }
    }
    return 0;
}

static DWORD WINAPI read_stream(void *data) {
    struct stream *s = (struct stream *)data;
    unsigned char b[1051];
    for (int pos = 0; pos < PAYLOAD;) {
        int n = PAYLOAD - pos < (int)sizeof(b) ? PAYLOAD - pos : (int)sizeof(b);
        if (s->from_pipe) {
            n = recv(s->tcp, (char *)b, n, 0);
        } else {
            DWORD count;
            if (!ReadFile(s->pipe, b, (DWORD)n, &count, NULL)) return 1;
            n = (int)count;
        }
        if (n <= 0) return 1;
        for (int i = 0; i < n; ++i) if (b[i] != sample(s->seed, pos + i)) return 1;
        pos += n;
    }
    return 0;
}

static HANDLE child;
static void check(int ok, const char *detail) {
    if (ok) return;
    fprintf(stderr, "FAIL %s win32=%lu socket=%d\n", detail, GetLastError(), WSAGetLastError());
    if (child) TerminateProcess(child, 2);
    ExitProcess(1);
}

static void test_session(SOCKET listener, int round) {
    HANDLE pipe = INVALID_HANDLE_VALUE, threads[4];
    SOCKET tcp;
    struct stream directions[2];
    fd_set readable;
    struct timeval timeout = {15, 0};
    for (int attempt = 0; attempt < 200; ++attempt) {
        pipe = CreateFileA(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (pipe != INVALID_HANDLE_VALUE) break;
        Sleep(50);
    }
    check(pipe != INVALID_HANDLE_VALUE, "open debugger pipe");
    FD_ZERO(&readable);
    FD_SET(listener, &readable);
    check(select(0, &readable, NULL, NULL, &timeout) == 1, "accept deadline");
    tcp = accept(listener, NULL, NULL);
    check(tcp != INVALID_SOCKET, "accept");
    for (int i = 0; i < 2; ++i) {
        directions[i].pipe = pipe;
        directions[i].tcp = tcp;
        directions[i].seed = round * 53 + i * 11;
        directions[i].from_pipe = i;
        threads[2*i] = CreateThread(NULL, 0, write_stream, &directions[i], 0, NULL);
        threads[2*i+1] = CreateThread(NULL, 0, read_stream, &directions[i], 0, NULL);
        check(threads[2*i] && threads[2*i+1], "threads");
    }
    check(WaitForMultipleObjects(4, threads, TRUE, 20000) == WAIT_OBJECT_0, "duplex deadline");
    for (int i = 0; i < 4; ++i) {
        DWORD rc = 1;
        check(GetExitCodeThread(threads[i], &rc) && rc == 0, "byte mismatch or stream failure");
        CloseHandle(threads[i]);
    }
    if (round == 1) {
        char byte;
        DWORD ms = 5000;
        CloseHandle(pipe);
        setsockopt(tcp, SOL_SOCKET, SO_RCVTIMEO, (char *)&ms, sizeof(ms));
        check(recv(tcp, &byte, 1, 0) == 0, "pipe EOF propagation");
        closesocket(tcp);
    } else {
        char byte;
        DWORD count;
        shutdown(tcp, SD_BOTH);
        closesocket(tcp);
        check(!ReadFile(pipe, &byte, 1, &count, NULL) || !count, "tcp EOF propagation");
        CloseHandle(pipe);
    }
    printf("PASS connection %d: %d bytes each direction + EOF\n", round, PAYLOAD);
    fflush(stdout);
}

int main(void) {
    PROCESS_INFORMATION pi = {0};
    STARTUPINFOA si = {0};
    WSADATA wsa;
    struct sockaddr_in addr = {0};
    SOCKET listener;
    char command[96];
    int len = sizeof(addr);
    si.cb = sizeof(si);
    check(WSAStartup(MAKEWORD(2,2), &wsa) == 0, "winsock");
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    check(listener != INVALID_SOCKET && !bind(listener,(struct sockaddr *)&addr,len)
          && !getsockname(listener,(struct sockaddr *)&addr,&len) && !listen(listener,1), "loopback");
    snprintf(command,sizeof(command),"reverse-kd-pipe.exe %hu",ntohs(addr.sin_port));
    check(CreateProcessA(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi), "launch bridge");
    child = pi.hProcess;
    CloseHandle(pi.hThread);
    for (int i = 1; i <= 3; ++i) test_session(listener, i);
    TerminateProcess(child, 0);
    WaitForSingleObject(child, 5000);
    CloseHandle(child);
    closesocket(listener);
    WSACleanup();
    return 0;
}
