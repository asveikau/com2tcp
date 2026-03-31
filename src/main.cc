/*
 Copyright (C) 2026 Andrew Sveikauskas

 Permission to use, copy, modify, and distribute this software for any
 purpose with or without fee is hereby granted, provided that the above
 copyright notice and this permission notice appear in all copies.
*/

#include <common/error.h>
#include <common/logger.h>
#include <common/misc.h>
#include <common/c++/handle.h>

#include <pollster/sockapi.h>
#include <pollster/pollster.h>

#include <string.h>

#include <intsafe.h>
#include <strsafe.h>

#include <algorithm>
#include <memory>
#include <vector>

static WCHAR szDevice[MAX_PATH];
static WCHAR szConfigString[1024];

static std::shared_ptr<common::FileHandle> serialPort;
static std::vector<std::shared_ptr<pollster::StreamSocket>> clients;

static void
OnClose()
{
   if (serialPort.get() && serialPort->Valid())
   {
      CancelIo(serialPort->Get());
      serialPort = std::shared_ptr<common::FileHandle>();
   }
}

static void
OnError()
{
   for (auto &client : clients)
   {
      client->Close();
   }
   clients.resize(0);
   OnClose();
}

static void
TryRead(const std::shared_ptr<std::vector<unsigned char>> &buf)
{
   error err;

   if (!serialPort.get())
   {
      try
      {
         serialPort = std::make_shared<common::FileHandle>();
      }
      catch (const std::bad_alloc &)
      {
         ERROR_SET(&err, nomem);
      }
   }
   if (!serialPort->Valid())
   {
      *serialPort = CreateFile(
         szDevice,
         GENERIC_READ | GENERIC_WRITE,
         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
         nullptr,
         OPEN_EXISTING,
         FILE_FLAG_OVERLAPPED,
         INVALID_HANDLE_VALUE
      );
      if (!serialPort->Valid())
         ERROR_SET(&err, win32, GetLastError());
      if (*szConfigString)
      {
         DCB dcb = {0};
         dcb.DCBlength = sizeof(&dcb);
         if (!GetCommState(serialPort->Get(), &dcb))
            ERROR_SET(&err, win32, GetLastError());
         if (!BuildCommDCB(szConfigString, &dcb))
            ERROR_SET(&err, win32, GetLastError());
         if (!SetCommState(serialPort->Get(), &dcb))
            ERROR_SET(&err, win32, GetLastError());
      }

      // Return a partial read after 10ms of waiting.
      //
      COMMTIMEOUTS timeouts = {0};
      timeouts.ReadIntervalTimeout = 10;
      if (!SetCommTimeouts(serialPort->Get(), &timeouts))
         ERROR_SET(&err, win32, GetLastError());
   }

   try
   {
      if (!buf->size())
         buf->resize(4096);
   }
   catch (const std::bad_alloc &)
   {
      ERROR_SET(&err, nomem);
   }

   auto &port = serialPort;
   pollster::ReadFileAsync(
      nullptr,
      port,
      nullptr,
      buf->data(),
      buf->size(),
      [] (error *err) -> void { OnError(); },
      [buf] (size_t n, error *err) -> void
      {
         for (auto &client : clients)
         {
            client->Write(buf->data(), n);
         }
         TryRead(buf);
      }
   );
exit:
   if (ERROR_FAILED(&err))
      OnError();
}

static void TryRead()
{
   TryRead(std::make_shared<std::vector<unsigned char>>());
}

static void
OnNetworkClient(
   const std::shared_ptr<pollster::StreamSocket> &fd,
   error *err
)
{
   try
   {
      clients.push_back(fd);
   }
   catch (const std::bad_alloc)
   {
      ERROR_SET(err, nomem);
   }
   fd->on_error = fd->on_closed = [fd] (error *err)
   {
      auto it = std::remove_if(clients.begin(), clients.end(), [&] (auto p) -> bool { return p == fd; });
      auto r = clients.end() - it;
      clients.erase(it, clients.end());
      fd->on_error = fd->on_closed = [] (error *err) {};
      if (!clients.size())
         OnClose();
   };
   if (clients.size() == 1)
      TryRead();
   auto &serial = serialPort;
   fd->on_recv = [serial] (const void *buf, size_t n, error *err) -> void
   {
      pollster::WriteFileAsync(
         nullptr,
         serial,
         nullptr,
         buf,
         n,
         [] (error *err) -> void { OnError(); },
         [n] (size_t m, error *err) -> void
         {
            if (n != m)
            {
               log_printf("serial port: short write");
               OnError();
            }
         }
      );
   };
exit:;
}

static bool
check_atoi(PCWSTR str, int *i)
{
   char buf[64];
   int n = WideCharToMultiByte(CP_UTF8, 0, str, wcslen(str), buf, sizeof(buf)-1, nullptr, nullptr);
   if (!n || n >= sizeof(buf))
      return false;
   buf[n] = 0;
   return check_atoi(buf, i);
}

int wmain(int argc, wchar_t **argv)
{
   error err;
   common::Pointer<pollster::waiter> eventLoop;
   common::Pointer<pollster::Certificate> pem;
   pollster::StreamServer tcpServer, tlsServer;
   FILE *file = nullptr;
   bool usage = false;
   std::vector<int> tcpPorts, tlsPorts;

   log_register_callback(
      [] (void *np, const char *p) -> void { fputs(p, stderr); },
      nullptr
   );

   pollster::create(eventLoop.GetAddressOf(), &err);
   ERROR_CHECK(&err);

   pollster::set_common_queue(eventLoop.Get());

   for (int i=0; i<argc; ++i)
   {
      auto arg = argv[i];

      if (!wcscmp(arg, L"-l") || !wcscmp(arg, L"-list"))
      {
         PWSTR buf = nullptr;
         size_t alloc = 0, desired = 1024;

         for (;;)
         {
            if (desired != alloc)
            {
               if (!buf)
                  buf = (PWSTR)malloc(desired);
               else
               {
                  PVOID p = realloc(buf, desired);
                  if (!p)
                     free(buf);
                  buf = (PWSTR)p;
               }
               if (!buf)
                  ERROR_SET(&err, nomem);
               alloc = desired;
            }
            if (!QueryDosDevice(nullptr, buf, alloc/sizeof(WCHAR)))
            {
               DWORD gle = GetLastError();
               if (gle != ERROR_INSUFFICIENT_BUFFER)
               {
                  free(buf);
                  ERROR_SET(&err, win32, gle);
               }
               HRESULT hr = SizeTMult(desired, 2, &desired);
               if (FAILED(hr))
               {
                  free(buf);
                  ERROR_SET(&err, win32, hr);
               }
               continue;
            }
            break;
         }

         PCWSTR p = buf;
         while (*p)
         {
            size_t l = wcslen(p);

            HANDLE h = CreateFile(
               p,
               GENERIC_READ,
               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
               OPEN_EXISTING,
               FILE_ATTRIBUTE_NORMAL,
               INVALID_HANDLE_VALUE
            );
            if (h != INVALID_HANDLE_VALUE)
            {
               DCB dcb = {0};
               dcb.DCBlength = sizeof(&dcb);
               if (GetCommState(h, &dcb))
                  printf("%ls\n", p);
               CloseHandle(h);
            }

            p += (l + 1);
         }

         free(buf);
         goto cleanup;
      }
      else if (!wcscmp(arg, L"-d") || !wcscmp(arg, L"-device"))
      {
         if (i + 1 >= argc)
         {
            usage = true;
            ERROR_SET(&err, unknown, "expected: -device <filename|COM[0-9]|[0-9]>");
         }
         PCWSTR dev = argv[++i];
         int port = 0;
         HRESULT hr = S_OK;
         if (check_atoi(dev, &port))
            hr = StringCchPrintf(szDevice, ARRAY_SIZE(szDevice), L"\\\\.\\COM%d", port);
         else
            hr = StringCchPrintf(
               szDevice, ARRAY_SIZE(szDevice),
               L"%s%s",
               wcspbrk(szDevice, L"\\/") ? L"\\\\.\\" : L"",
               dev
            );
         if (FAILED(hr))
            ERROR_SET(&err, win32, hr);
      }
      else if (!wcscmp(arg, L"-c") || !wcscmp(arg, L"-config"))
      {
         if (i + 1 >= argc)
         {
            usage = true;
            ERROR_SET(&err, unknown, "expected: -config <string>");
         }
         PCWSTR configString = argv[++i];
         HRESULT hr = StringCchCopy(szConfigString, ARRAY_SIZE(szConfigString), configString);
         if (FAILED(hr))
            ERROR_SET(&err, win32, hr);
      }
      else if (!wcscmp(arg, L"-pemfile"))
      {
         if (i + 1 >= argc)
         {
            usage = true;
            ERROR_SET(&err, unknown, "expected: -pemfile <filename>");
         }
         ++i;
         auto pemFilename = argv[i];
         common::Pointer<common::Stream> pemStream;

         if (pem.Get())
         {
            usage = true;
            ERROR_SET(&err, unknown, "-pemfile specified twice");
         }

         file = _wfopen(pemFilename, L"rb");
         if (!file)
            ERROR_SET(&err, errno, errno);

         common::CreateStream(file, pemStream.GetAddressOf(), &err);
         ERROR_CHECK(&err);

         file = nullptr;

         pollster::CreateCertificate(pemStream.Get(), pem.GetAddressOf(), &err);
         ERROR_CHECK(&err);
      }
      else if (!wcscmp(arg, L"-tls") || !wcscmp(arg, L"-ssl"))
      {
         int port = -1;
         if (i+1 >= argc ||
             !check_atoi(argv[i+1], &port))
         {
            usage = true;
            ERROR_SET(&err, unknown, "expected: -tls [port]");
         }
         ++i;

         try
         {
            tlsPorts.push_back(port);
         }
         catch (const std::bad_alloc &)
         {
            ERROR_SET(&err, nomem);
         }
      }
      else if (!wcscmp(arg, L"-tcp"))
      {
         int port = -1;
         if (i+1 >= argc ||
             !check_atoi(argv[i+1], &port))
         {
            usage = true;
            ERROR_SET(&err, unknown, "expected: -tcp [port]");
         }
         ++i;

         try
         {
            tcpPorts.push_back(port);
         }
         catch (const std::bad_alloc &)
         {
            ERROR_SET(&err, nomem);
         }
      }
   }

   usage = true;
   if (tlsPorts.size() && !pem.Get())
      ERROR_SET(&err, unknown, "-tls or -ssl specified without -pemfile");
   if (!*szDevice)
      ERROR_SET(&err, unknown, "expected -device");
   if (!tlsPorts.size() && !tcpPorts.size())
      ERROR_SET(&err, unknown, "expected -tls or -tcp");
   usage = false;

   tcpServer.on_client = OnNetworkClient;
   tlsServer.on_client = [pem] (const std::shared_ptr<pollster::StreamSocket> &fd, error *err) -> void
   {
      pollster::SslArgs args;

      args.ServerMode = true;
      args.Certificate = pem;

      pollster::CreateSslFilter(args, fd->filter, err);
      ERROR_CHECK(err);
      fd->CheckFilter(err);
      ERROR_CHECK(err);

      OnNetworkClient(fd, err);
   exit:;
   };

   for (auto port : tlsPorts)
   {
      tlsServer.AddPort(port, &err);
      ERROR_CHECK(&err);
   }

   for (auto port : tcpPorts)
   {
      tcpServer.AddPort(port, &err);
      ERROR_CHECK(&err);
   }

   while (1)
   {
      eventLoop->exec(&err);
      ERROR_CHECK(&err);
   }

cleanup:
   return 0;
exit:
   if (usage)
   {
      fprintf(stderr, "\nThis program shares a serial port over TCP.\n"
                       "\nusage:\n\n"
                       "com2tcp -list\n\tList devices.\n"
                       "com2tcp -device <serial port> -tcp <port>\n\tUnencrypted TCP server.\n"
                       "com2tcp -device <serial port> -pemfile <cert.pem> -tls <port>\n\tTLS/SSL server.  PEM file should contain cert chain and private key.\n"
                       "com2tcp -device <serial port> -config baud=115200 ...\n\tExample to set baud rate.  Full options for config string at MSDN for BuildCommDCB().\n"
                       "\nNote it is possible to specify both -tcp and -tls, including multiple times for multiple ports.\n"
      );
   }
   if (file) fclose(file);
   return 1;
}
