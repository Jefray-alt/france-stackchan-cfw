#include "RobotTranscription.h"
#include "RobotAudio.h"
#include "TranscriptionUpload.h"

#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <esp_system.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>

#if __has_include("LocalConfig.h")
#include "LocalConfig.h"
#endif

namespace
{
#if defined(ROBOT_WIFI_SSID) && defined(ROBOT_WIFI_PASSWORD) && defined(ROBOT_TRANSCRIPTION_WS_URL)
  constexpr bool kHasConfiguration = true;
  constexpr char kSsid[] = ROBOT_WIFI_SSID;
  constexpr char kPassword[] = ROBOT_WIFI_PASSWORD;
  constexpr char kWsUrl[] = ROBOT_TRANSCRIPTION_WS_URL;
#else
  constexpr bool kHasConfiguration = false;
  constexpr char kSsid[] = "";
  constexpr char kPassword[] = "";
  constexpr char kWsUrl[] = "";
#endif

  constexpr uint32_t kConnectTimeoutMs = 10000;
  constexpr uint32_t kIoIdleTimeoutMs = 5000;
  constexpr uint32_t kReconnectIntervalMs = 10000;
  constexpr uint32_t kWorkerStackBytes = 6144;

  bool elapsed(uint32_t now, uint32_t start, uint32_t limit)
  {
    return static_cast<uint32_t>(now - start) >= limit;
  }

  void pauseWorker()
  {
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  bool wouldBlock()
  {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  }

  // The only socket owner. No explicit drain, request retry, or task deletion.
  // SDK close can wait beyond the logical deadline; acknowledgment follows it.
  struct Socket
  {
    int fd = -1;

    ~Socket()
    {
      while (fd >= 0)
      {
        if (lwip_close(fd) == 0 || errno == EBADF)
        {
          fd = -1;
        }
        else
        {
          // lwip_close only frees its socket after successful prepare-delete.
          // Retain ownership after an exceptional close failure. Never publish
          // release while a descriptor is still owned; a main-task timeout is
          // allowed to finish the interaction but cannot grant a new capture.
          pauseWorker();
        }
      }
    }
  };
} // namespace

struct RobotTranscription::Runtime
{
  struct Request
  {
    RobotAudio* audio;
    uint32_t requestId;
    uint32_t acceptedAt;
  };

  RobotTranscription* owner = nullptr;
  TranscriptionProtocol::Endpoint endpoint;
  std::atomic<bool> wifiReady{false};
  std::atomic<Error> earlyError{Error::NONE};
  QueueHandle_t requests = nullptr;
  QueueHandle_t results = nullptr;
  TaskHandle_t worker = nullptr;
  StaticQueue_t requestQueue;
  StaticQueue_t resultQueue;
  uint8_t requestStorage[sizeof(Request)];
  uint8_t resultStorage[sizeof(uint8_t)];
  Result result;
  char message[TranscriptionProtocol::kMaxVoiceMessageBytes];
  TranscriptionUpload::Session session;

  void run();
  void perform(const Request& request);
  Error exchange(const Request& request, TranscriptionProtocol::VoiceMessageParser& parser);
};

RobotTranscription::Error RobotTranscription::begin()
{
  if (began)
  {
    return initializationError;
  }
  began = true;
  if (!kHasConfiguration)
  {
    return initializationError = Error::NOT_CONFIGURED;
  }

  TranscriptionProtocol::Endpoint endpoint;
  if (sizeof(kSsid) <= 1 || sizeof(kSsid) > 33 || sizeof(kPassword) > 64
      || !TranscriptionProtocol::parseWebSocketUrl(kWsUrl, endpoint))
  {
    return initializationError = Error::INVALID_CONFIGURATION;
  }

  // Queues and the one response buffer occupy static storage, even if task
  // allocation fails. No second PCM allocation and no per-request queue/task.
  static Runtime storage;
  if (storage.owner)
  {
    return initializationError = Error::WORKER_UNAVAILABLE;
  }
  storage.owner = this;
  storage.endpoint = endpoint;
  storage.requests = xQueueCreateStatic(
      1, sizeof(Runtime::Request), storage.requestStorage, &storage.requestQueue);
  storage.results =
      xQueueCreateStatic(1, sizeof(uint8_t), storage.resultStorage, &storage.resultQueue);
  if (!storage.requests || !storage.results
      || xTaskCreate(workerEntry, "transcription", kWorkerStackBytes, &storage,
             tskIDLE_PRIORITY + 1, &storage.worker)
             != pdPASS)
  {
    return initializationError = Error::WORKER_UNAVAILABLE;
  }

  runtime = &storage;
  return initializationError = Error::NONE;
}

RobotTranscription::Readiness RobotTranscription::readiness() const
{
  if (hasPendingRequest())
  {
    return Readiness::BUSY;
  }
  switch (initializationError)
  {
    case Error::NOT_CONFIGURED:
      return Readiness::UNCONFIGURED;
    case Error::INVALID_CONFIGURATION:
      return Readiness::INVALID_CONFIGURATION;
    case Error::NONE:
      return runtime && runtime->wifiReady.load() ? Readiness::READY : Readiness::CONNECTING;
    default:
      return Readiness::WORKER_UNAVAILABLE;
  }
}

RobotTranscription::Error RobotTranscription::startSession(
    RobotAudio& audio, uint32_t requestId, uint32_t acceptedAt)
{
  if (initializationError != Error::NONE)
  {
    return initializationError;
  }
  if (hasPendingRequest())
  {
    return Error::BUSY;
  }
  if (!runtime || !runtime->wifiReady.load())
  {
    return Error::WIFI_DISCONNECTED;
  }
  if (!audio.prepareQueuedPlayback())
  {
    return Error::PLAYBACK_UNAVAILABLE;
  }
  runtime->session.ready.store(false, std::memory_order_relaxed);
  runtime->session.attached.store(false, std::memory_order_relaxed);
  runtime->session.cancelled.store(false, std::memory_order_relaxed);
  runtime->earlyError.store(Error::NONE, std::memory_order_release);
  const Runtime::Request request{&audio, requestId, acceptedAt};
  if (xQueueSend(runtime->requests, &request, 0) != pdTRUE)
  {
    audio.cancelQueuedPlayback();
    audio.releasePlaybackProducer(); // No worker received this reservation.
    return Error::BUSY;
  }
  requestedAudio = &audio;
  pending = true;
  return Error::NONE;
}

bool RobotTranscription::captureReady() const
{
  return pending && !borrowed && runtime->session.ready.load(std::memory_order_acquire)
         && activeError() == Error::NONE;
}

RobotTranscription::Error RobotTranscription::attachStream()
{
  if (!captureReady())
  {
    return Error::BUSY;
  }
  if (!requestedAudio->borrowStream())
  {
    return Error::INVALID_CLIP;
  }
  borrowed = true;
  runtime->session.attached.store(true, std::memory_order_release);
  return Error::NONE;
}

void RobotTranscription::cancel()
{
  if (pending)
  {
    runtime->session.cancelled.store(true, std::memory_order_release);
  }
}

RobotTranscription::Error RobotTranscription::activeError() const
{
  return pending ? runtime->earlyError.load(std::memory_order_acquire) : Error::NONE;
}

bool RobotTranscription::poll(Result& result)
{
  uint8_t acknowledged;
  if (!pending || xQueueReceive(runtime->results, &acknowledged, 0) != pdTRUE)
  {
    return false;
  }
  // Publication occurs after close and the worker's final ring access.
  result = runtime->result;
  if (borrowed)
  {
    requestedAudio->releaseStream();
  }
  requestedAudio->releasePlaybackProducer();
  borrowed = false;
  requestedAudio = nullptr;
  pending = false;
  return true;
}

void RobotTranscription::workerEntry(void* context)
{
  static_cast<Runtime*>(context)->run();
}

void RobotTranscription::Runtime::run()
{
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  bool attempted = false;
  uint32_t lastAttempt = 0;
  for (;;)
  {
    const uint32_t now = millis();
    const bool connected = WiFi.status() == WL_CONNECTED;
    wifiReady.store(connected);
    if (!connected && (!attempted || elapsed(now, lastAttempt, kReconnectIntervalMs)))
    {
      // begin() starts association; there is no wait-for-connection loop.
      // A single worker schedules retries, including after a lost connection.
      WiFi.disconnect(false, false);
      WiFi.begin(kSsid, kPassword);
      attempted = true;
      lastAttempt = now;
    }

    Request request;
    if (xQueueReceive(requests, &request, pdMS_TO_TICKS(50)) == pdTRUE)
    {
      perform(request);
      const uint8_t acknowledged = 1;
      // Capacity is one; main cannot submit again before consuming this result.
      xQueueOverwrite(results, &acknowledged);
    }
  }
}

void RobotTranscription::Runtime::perform(const Request& request)
{
  result.error = Error::NONE;
  result.audioReply = false;
  result.textLength = 0;
  result.text[0] = '\0';
  result.requestId = request.requestId;
  TranscriptionProtocol::VoiceMessageParser parser(message, result.text);
  if (WiFi.status() != WL_CONNECTED)
  {
    wifiReady.store(false);
    result.error = Error::WIFI_DISCONNECTED;
    request.audio->cancelQueuedPlayback();
    earlyError.store(result.error, std::memory_order_release);
  }
  else
  {
    result.error = exchange(request, parser);
  }
  result.textLength = result.error == Error::NONE ? parser.textLength() : 0;
  if (result.error != Error::NONE)
  {
    request.audio->cancelQueuedPlayback();
    result.text[0] = '\0';
  }
}

RobotTranscription::Error RobotTranscription::Runtime::exchange(
    const Request& request, TranscriptionProtocol::VoiceMessageParser& parser)
{
  const auto report = [this, &request](Error error)
  {
    if (error != Error::NONE)
    {
      request.audio->cancelQueuedPlayback();
    }
    if (error != Error::NONE && error != Error::CANCELLED)
    {
      earlyError.store(error, std::memory_order_release);
    }
    return error;
  };
  Socket socket;
  socket.fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (socket.fd < 0)
  {
    return report(Error::CONNECT_FAILED);
  }

  const int flags = fcntl(socket.fd, F_GETFL, 0);
  const timeval timeout{static_cast<time_t>(kIoIdleTimeoutMs / 1000), 0};
  // MSG_DONTWAIT enforces nonblocking I/O; these socket timeouts are explicit
  // fallbacks. This SDK disables SO_LINGER, so do not set an unsupported option.
  if (flags < 0 || fcntl(socket.fd, F_SETFL, flags | O_NONBLOCK) < 0
      || setsockopt(socket.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0
      || setsockopt(socket.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
  {
    return report(Error::IO_FAILED);
  }

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(endpoint.port);
  const auto* ip = endpoint.address;
  address.sin_addr.s_addr =
      htonl((static_cast<uint32_t>(ip[0]) << 24) | (static_cast<uint32_t>(ip[1]) << 16)
            | (static_cast<uint32_t>(ip[2]) << 8) | ip[3]);
  const uint32_t connectStartedAt = request.acceptedAt;
  const int connected =
      ::connect(socket.fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
  if (connected < 0 && errno != EINPROGRESS)
  {
    return report(Error::CONNECT_FAILED);
  }
  while (connected < 0)
  {
    const uint32_t now = millis();
    if (session.cancelled.load(std::memory_order_acquire))
    {
      return Error::CANCELLED;
    }
    if (elapsed(now, connectStartedAt, kConnectTimeoutMs))
    {
      return report(Error::TIMED_OUT);
    }
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(socket.fd, &writable);
    timeval immediate{};
    const int selected = select(socket.fd + 1, nullptr, &writable, nullptr, &immediate);
    if (selected < 0 && errno != EINTR)
    {
      return report(Error::CONNECT_FAILED);
    }
    if (selected > 0)
    {
      int error = 0;
      socklen_t length = sizeof(error);
      if (getsockopt(socket.fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error)
      {
        return report(Error::CONNECT_FAILED);
      }
      break;
    }
    pauseWorker();
  }

  struct SocketIo : TranscriptionUpload::Io
  {
    explicit SocketIo(int fd) : fd(fd)
    {
    }
    int fd;
    uint32_t randomMask() override
    {
      return esp_random();
    }
    int write(const uint8_t* bytes, size_t count) override
    {
      const int sent = ::send(fd, bytes, count, MSG_DONTWAIT);
      return sent >= 0 ? sent : (wouldBlock() ? -1 : -2);
    }
    int read(uint8_t* bytes, size_t count) override
    {
      const int received = ::recv(fd, bytes, count, MSG_DONTWAIT);
      return received >= 0 ? received : (wouldBlock() ? -1 : -2);
    }
  } io(socket.fd);
  // Fresh 128-bit nonce; expected accept is SHA1(key + RFC6455 GUID).
  uint8_t nonce[16];
  for (size_t i = 0; i < sizeof(nonce); i += 4)
  {
    const uint32_t random = esp_random();
    std::memcpy(nonce + i, &random, 4);
  }
  unsigned char key[25] = {};
  size_t encoded = 0;
  if (mbedtls_base64_encode(key, sizeof(key), &encoded, nonce, sizeof(nonce)) != 0)
  {
    return report(Error::IO_FAILED);
  }
  char challenge[61];
  std::snprintf(challenge, sizeof(challenge), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
  unsigned char digest[20];
  unsigned char expected[29] = {};
  if (mbedtls_sha1(reinterpret_cast<const unsigned char*>(challenge), 60, digest) != 0
      || mbedtls_base64_encode(expected, sizeof(expected), &encoded, digest, sizeof(digest)) != 0)
  {
    return report(Error::IO_FAILED);
  }
  TranscriptionUpload upload(*request.audio, endpoint, parser, session,
      reinterpret_cast<const char*>(key), reinterpret_cast<const char*>(expected),
      request.acceptedAt);
  while (!upload.done())
  {
    upload.update(millis(), io);
    if (!upload.done())
    {
      pauseWorker();
    }
  }
  result.audioReply = upload.error() == Error::NONE && upload.hasAudioReply();
  return report(upload.error());
}

const char* RobotTranscription::errorMessage(Error error)
{
  switch (error)
  {
    case Error::NONE:
      return "none";
    case Error::CANCELLED:
      return "stream cancelled";
    case Error::NOT_CONFIGURED:
      return "transcription is unconfigured (include/LocalConfig.h)";
    case Error::INVALID_CONFIGURATION:
      return "invalid Wi-Fi or numeric IPv4 WebSocket URL";
    case Error::WORKER_UNAVAILABLE:
      return "transcription worker could not start";
    case Error::WIFI_DISCONNECTED:
      return "Wi-Fi is disconnected; retry after connection";
    case Error::BUSY:
      return "previous transcription has not finished cleanup";
    case Error::INVALID_CLIP:
      return "no active recording stream to transcribe";
    case Error::PLAYBACK_UNAVAILABLE:
      return "reply playback buffer is unavailable";
    case Error::CONNECT_FAILED:
      return "could not connect to voice gateway";
    case Error::IO_FAILED:
      return "transcription socket I/O failed";
    case Error::TIMED_OUT:
      return "transcription transport timed out";
    case Error::GATEWAY_REJECTED:
      return "voice gateway rejected session";
    case Error::MALFORMED_RESPONSE:
      return "invalid transcription response framing or media";
    case Error::RESPONSE_TOO_LARGE:
      return "transcription response exceeded storage limit";
    case Error::INVALID_UTF8:
      return "transcription response is not valid UTF-8";
  }
  return "unknown transcription error";
}
