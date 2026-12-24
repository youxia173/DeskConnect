/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2015 - 2016 Synergy App Ltd
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SecureSocket.h"
#include "ScreenRoute.h"
#include "SecureUtils.h"
#include "io/StreamFilter.h"
#include <QHostAddress>

#include "arch/ArchException.h"
#include "base/IEventQueue.h"
#include "base/Log.h"
#include "common/Settings.h"
#include "deskflow/ipc/CoreIpc.h"
#include "mt/Lock.h"
#include "net/FingerprintDatabase.h"
#include "net/TCPSocket.h"
#include "net/TSocketMultiplexerMethodJob.h"
#include <net/SslLogger.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <openssl/err.h>
#include <openssl/ssl.h>

//
// SecureSocket
//
static const std::size_t s_maxInputBufferSize = 1024 * 1024;

static const float s_retryDelay = 0.01f;

struct Ssl
{
  SSL_CTX *m_context = nullptr;
  SSL *m_ssl = nullptr;
};

#ifdef Q_OS_WIN
#include <winsock2.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif

QJsonObject SecureSocket::peerRoute(deskflow::IStream *stream, bool screenSharing)
{
  auto *filter = dynamic_cast<StreamFilter *>(stream);
  auto *socket = filter ? dynamic_cast<SecureSocket *>(filter->getStream()) : nullptr;
  if (!socket || socket->m_securityLevel != SecurityLevel::PeerAuth)
    return {};
  std::unique_lock guard(socket->ssl_mutex_);
  if (!socket->m_secureReady || !socket->m_ssl || !socket->m_ssl->m_ssl)
    return {};
  auto *ssl = socket->m_ssl->m_ssl;
  const auto fd = SSL_get_fd(ssl);
  sockaddr_storage local{}, remote{};
#ifdef Q_OS_WIN
  int localSize = sizeof(local), remoteSize = sizeof(remote);
#else
  socklen_t localSize = sizeof(local), remoteSize = sizeof(remote);
#endif
  if (getsockname(fd, reinterpret_cast<sockaddr *>(&local), &localSize) ||
      getpeername(fd, reinterpret_cast<sockaddr *>(&remote), &remoteSize))
    return {};
  const QHostAddress a(QHostAddress(reinterpret_cast<sockaddr *>(&local)).toIPv4Address());
  const QHostAddress b(QHostAddress(reinterpret_cast<sockaddr *>(&remote)).toIPv4Address());
  if (!screenSharing && (!a.isPrivateUse() || !b.isPrivateUse() || a.isLoopback() || b.isLoopback()))
    return {};
  const auto *certificate = SSL_get0_peer_certificate(ssl);
  if (!certificate)
    return {};
  const auto pin = deskflow::sslCertFingerprint(certificate, QCryptographicHash::Sha256);
  guard.unlock(); // Do not hold the input stream lock while enumerating network interfaces.
  if (!pin.isValid() || (screenSharing && !deskflow::screenRouteAllowed(a, b)))
    return {};
  return {{"local", a.toString()}, {"ip", b.toString()}, {"pin", QString::fromLatin1(pin.data.toHex())}};
}

static int verifyIgnoreCertCallback(X509_STORE_CTX *, void *)
{
  return 1;
}

SecureSocket::SecureSocket(
    IEventQueue *events, SocketMultiplexer *socketMultiplexer, IArchNetwork::AddressFamily family,
    SecurityLevel securityLevel
)
    : TCPSocket(events, socketMultiplexer, family),
      m_securityLevel{securityLevel}
{
  // do nothing
}

SecureSocket::SecureSocket(
    IEventQueue *events, SocketMultiplexer *socketMultiplexer, ArchSocket socket, SecurityLevel securityLevel
)
    : TCPSocket(events, socketMultiplexer, socket),
      m_securityLevel{securityLevel}
{
  // do nothing
}

SecureSocket::~SecureSocket()
{
  freeSSL();
  free(m_writeStaticBuffer);
}

void SecureSocket::close()
{
  freeSSL();
  TCPSocket::close();
}

void SecureSocket::connect(const NetworkAddress &addr)
{
  getEvents()->addHandler(EventTypes::DataSocketConnected, getEventTarget(), [this](const auto &e) {
    handleTCPConnected(e);
  });
  TCPSocket::connect(addr);
}

ISocketMultiplexerJob *SecureSocket::newJob()
{
  // after TCP connection is established, SecureSocket will pick up
  // connected event and do secureConnect. However, we must ensure
  // that the multiplexer has a job to actually detect that connection.
  if (isConnected() && !m_secureReady) {
    if (m_ssl && m_ssl->m_ssl) {
      // we are in the middle of a secure handshake
      return new TSocketMultiplexerMethodJob<SecureSocket>(
          this, &SecureSocket::serviceConnect, getSocket(), isReadable(), isWritable()
      );
    }
    return nullptr;
  }

  if (m_writeRetry) {
    return new TSocketMultiplexerMethodJob<SecureSocket>(
        this, &SecureSocket::serviceWriteRetry, getSocket(), m_writeNeedsRead, !m_writeNeedsRead
    );
  }
  return TCPSocket::newJob();
}

void SecureSocket::secureConnect()
{
  setJob(new TSocketMultiplexerMethodJob<SecureSocket>(
      this, &SecureSocket::serviceConnect, getSocket(), isReadable(), isWritable()
  ));
}

void SecureSocket::secureAccept()
{
  setJob(new TSocketMultiplexerMethodJob<SecureSocket>(
      this, &SecureSocket::serviceAccept, getSocket(), isReadable(), isWritable()
  ));
}

TCPSocket::JobResult SecureSocket::doRead()
{
  using enum JobResult;
  // SSL_write WANT_WRITE must be retried before any other TLS I/O.
  if (m_writeRetry || isFatal()) {
    return Retry;
  }
  uint8_t buffer[16 * 1024];
  static const auto bufferSize = std::size(buffer);
  memset(buffer, 0, bufferSize);
  int bytesRead = 0;
  int status = 0;

  if (isSecureReady()) {
    status = secureRead(buffer, bufferSize, bytesRead);
    if (status < 0) {
      return Break;
    } else if (status == 0) {
      return New;
    }
  } else {
    return Retry;
  }

  if (bytesRead > 0) {
    bool wasEmpty = (m_inputBuffer.getSize() == 0);

    // slurp up as much as possible
    do {
      m_inputBuffer.write(buffer, bytesRead);

      if (m_inputBuffer.getSize() > s_maxInputBufferSize) {
        break;
      }

      status = secureRead(buffer, bufferSize, bytesRead);
      if (status < 0) {
        return Break;
      }
    } while (bytesRead > 0 || status > 0);

    // send input ready if input buffer was empty
    if (wasEmpty) {
      sendEvent(EventTypes::StreamInputReady);
    }
  } else {
    // remote write end of stream hungup.  our input side
    // has therefore shutdown but don't flush our buffer
    // since there's still data to be read.
    sendEvent(EventTypes::StreamInputShutdown);
    if (!isWritable() && m_inputBuffer.getSize() == 0) {
      sendEvent(EventTypes::SocketDisconnected);
      setConnected(false);
    }
    setReadable(false);
    return New;
  }

  return Retry;
}

TCPSocket::JobResult SecureSocket::doWrite()
{
  using enum JobResult;

  // write data
  int bufferSize = 0;
  int bytesWrote = 0;
  int status = 0;

  if (m_writeRetry) {
    bufferSize = m_writeRetrySize;
  } else {
    bufferSize = static_cast<int>(std::min<uint32_t>(m_outputBuffer.getSize(), 64 * 1024));
    if (bufferSize != 0) {
      if (bufferSize > m_writeStaticBufferSize) {
        void *allocated = realloc(m_writeStaticBuffer, bufferSize);
        if (allocated == nullptr) {
          LOG_ERR("failed to allocate TLS write buffer");
          isFatal(true);
          disconnect();
          return Break;
        }
        m_writeStaticBuffer = allocated;
        m_writeStaticBufferSize = bufferSize;
      }
      memcpy(m_writeStaticBuffer, m_outputBuffer.peek(bufferSize), bufferSize);
    }
  }

  if (bufferSize == 0) {
    return Retry;
  }

  if (isSecureReady()) {
    status = secureWrite(m_writeStaticBuffer, bufferSize, bytesWrote);
    if (status > 0) {
      m_writeRetry = false;
    } else if (status < 0) {
      return Break;
    } else if (status == 0) {
      m_writeRetry = true;
      m_writeRetrySize = bufferSize;
      return New;
    }
  } else {
    return Retry;
  }

  if (bytesWrote > 0) {
    discardWrittenData(bytesWrote);
    return New;
  }

  return Retry;
}

int SecureSocket::secureRead(void *buffer, int size, int &read)
{
  std::scoped_lock ssl_lock{ssl_mutex_};

  if (m_ssl && m_ssl->m_ssl != nullptr && !isFatal()) {
    LOG_VERBOSE("reading secure socket");
    ERR_clear_error();
    read = SSL_read(m_ssl->m_ssl, buffer, size);

    int retry = 0;

    // Check result will cleanup the connection in the case of a fatal
    checkResult(read, retry);

    if (retry) {
      return 0;
    }

    if (isFatal()) {
      return -1;
    }
  }
  // According to SSL spec, the number of bytes read must not be negative and
  // not have an error code from SSL_get_error(). If this happens, it is
  // itself an error. Let the parent handle the case
  return read;
}

int SecureSocket::secureWrite(const void *buffer, int size, int &wrote)
{
  std::scoped_lock ssl_lock{ssl_mutex_};

  if (m_ssl && m_ssl->m_ssl != nullptr && !isFatal()) {
    LOG_VERBOSE("writing secure socket: %p", this);

    ERR_clear_error();
    wrote = SSL_write(m_ssl->m_ssl, buffer, size);

    int retry = 0;

    // Check result will cleanup the connection in the case of a fatal
    const int error = checkResult(wrote, retry);

    if (retry) {
      m_writeNeedsRead = error == SSL_ERROR_WANT_READ;
      return 0;
    }

    if (isFatal()) {
      return -1;
    }
  }
  // According to SSL spec, r must not be negative and not have an error code
  // from SSL_get_error(). If this happens, it is itself an error. Let the
  // parent handle the case
  return wrote;
}

bool SecureSocket::isSecureReady() const
{
  return m_secureReady;
}

void SecureSocket::initSsl(bool server)
{
  std::scoped_lock ssl_lock{ssl_mutex_};

  m_ssl = std::make_unique<Ssl>();

  initContext(server);
}

bool SecureSocket::loadCertificate(const QString &filename)
{
  std::scoped_lock ssl_lock{ssl_mutex_};

  if (filename.isEmpty()) {
    SslLogger::logError("tls certificate is not specified");
    return false;
  }

  if (!QFile::exists(filename)) {
    std::string errorMsg("tls certificate doesn't exist: ");
    errorMsg.append(filename.toStdString());
    SslLogger::logError(errorMsg);
    return false;
  }

  const auto fName = filename.toStdString();

  if (SSL_CTX_use_certificate_file(m_ssl->m_context, fName.c_str(), SSL_FILETYPE_PEM) <= 0) {
    SslLogger::logError("could not use tls certificate");
    return false;
  }

  if (SSL_CTX_use_PrivateKey_file(m_ssl->m_context, fName.c_str(), SSL_FILETYPE_PEM) <= 0) {
    SslLogger::logError("could not use tls private key");
    return false;
  }

  if (!SSL_CTX_check_private_key(m_ssl->m_context)) {
    SslLogger::logError("could not verify tls private key");
    return false;
  }

  return true;
}

void SecureSocket::initContext(bool server)
{
  SSL_library_init();

  const SSL_METHOD *method;

  // load & register all cryptos, etc.
  OpenSSL_add_all_algorithms();

  // load all error messages
  SSL_load_error_strings();
  SslLogger::logSecureLibInfo();

  if (server) {
    method = SSLv23_server_method();
  } else {
    method = SSLv23_client_method();
  }

  // create new context from method
  const auto *m = const_cast<SSL_METHOD *>(method);
  m_ssl->m_context = SSL_CTX_new(m);

  // Prevent the usage of of all version prior to TLSv1.2 as they are known to
  // be vulnerable
  SSL_CTX_set_options(
      m_ssl->m_context,
      SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 | SSL_OP_NO_TLSv1 | SSL_OP_NO_TLSv1_1 | SSL_OP_IGNORE_UNEXPECTED_EOF
  );

  if (m_ssl->m_context == nullptr) {
    SslLogger::logError();
  }

  if (m_securityLevel == SecurityLevel::PeerAuth) {
    // We want to ask for peer certificate, but not verify it. If we don't ask for peer
    // certificate, e.g. client won't send it.
    SSL_CTX_set_verify(m_ssl->m_context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    SSL_CTX_set_cert_verify_callback(m_ssl->m_context, verifyIgnoreCertCallback, nullptr);
  }
}

void SecureSocket::createSSL()
{
  // I assume just one instance is needed
  // get new SSL state with context
  if (m_ssl->m_ssl == nullptr) {
    assert(m_ssl->m_context != nullptr);
    m_ssl->m_ssl = SSL_new(m_ssl->m_context);
  }
}

void SecureSocket::freeSSL()
{
  // take socket from multiplexer ASAP otherwise the race condition
  // could cause events to get called on a dead object. TCPSocket
  // will do this, too, but the double-call is harmless
  setJob(nullptr);
  // The multiplexer takes ssl_mutex_ while running a job. Remove the job
  // before taking that lock, otherwise close and I/O can deadlock.
  std::scoped_lock ssl_lock{ssl_mutex_};
  const bool wasFatal = isFatal();
  isFatal(true);
  m_secureReady = false;
  m_writeRetry = false;
  if (m_ssl) {
    if (m_ssl->m_ssl != nullptr) {
      SSL_set_quiet_shutdown(m_ssl->m_ssl, 1);
      if (!wasFatal) {
        SSL_shutdown(m_ssl->m_ssl);
      }

      SSL_free(m_ssl->m_ssl);
      m_ssl->m_ssl = nullptr;
    }
    if (m_ssl->m_context != nullptr) {
      SSL_CTX_free(m_ssl->m_context);
      m_ssl->m_context = nullptr;
    }
    m_ssl = nullptr;
  }
}

int SecureSocket::secureAccept(int socket)
{
  std::scoped_lock ssl_lock{ssl_mutex_};

  createSSL();

  // set connection socket to SSL state
  SSL_set_fd(m_ssl->m_ssl, socket);

  LOG_VERBOSE("accepting secure socket");
  ERR_clear_error();
  int r = SSL_accept(m_ssl->m_ssl);

  static int retry;

  checkResult(r, retry);

  if (isFatal()) {
    // Never block here; this thread services every connected socket.
    // Historically a 1s sleep let any failed handshake DoS all clients.
    LOG_ERR("failed to accept secure socket");
    m_secureReady = false;
    retry = 0;
    return -1; // Fail
  }

  // If not fatal and no retry, state is good
  if (retry == 0) {
    if (m_securityLevel == SecurityLevel::PeerAuth && !verifyCertFingerprint(Settings::tlsTrustedClientsDb())) {
      retry = 0;
      disconnect();
      return -1; // Fail
    }
    m_secureReady = true;
    LOG_INFO("accepted secure socket");
    SslLogger::logSecureCipherInfo(m_ssl->m_ssl);
    SslLogger::logSecureConnectInfo(m_ssl->m_ssl);
    return 1;
  }

  // If not fatal and retry is set, not ready, and return retry
  if (retry > 0) {
    LOG_VERBOSE("retry accepting secure socket");
    m_secureReady = false;
    return 0;
  }

  // no good state exists here
  LOG_ERR("unexpected state attempting to accept connection");
  return -1; // Fail
}

int SecureSocket::secureConnect(int socket)
{
  if (!loadCertificate(Settings::value(Settings::Security::Certificate).toString())) {
    LOG_ERR("could not load client certificates");
    disconnect();
    return -1;
  }

  std::scoped_lock ssl_lock{ssl_mutex_};

  createSSL();

  // attach the socket descriptor
  SSL_set_fd(m_ssl->m_ssl, socket);

  LOG_VERBOSE("connecting secure socket");

  ERR_clear_error();
  int r = SSL_connect(m_ssl->m_ssl);

  static int retry;

  checkResult(r, retry);

  if (isFatal()) {
    LOG_ERR("failed to connect secure socket");
    retry = 0;
    return -1;
  }

  // If we should retry, not ready and return 0
  if (retry > 0) {
    LOG_VERBOSE("retry connect secure socket");
    m_secureReady = false;
    return 0;
  }

  retry = 0;
  // No error, set ready, process and return ok
  m_secureReady = true;
  if (verifyCertFingerprint(Settings::tlsTrustedServersDb())) {
    LOG_INFO("connected to secure socket");
    if (!showCertificate()) {
      disconnect();
      return -1; // Cert fail, error
    }
  } else {
    LOG_ERR("failed to verify server certificate fingerprint");
    disconnect();
    return -1; // Fingerprint failed, error
  }
  LOG_VERBOSE("connected secure socket");
  SslLogger::logSecureCipherInfo(m_ssl->m_ssl);
  SslLogger::logSecureConnectInfo(m_ssl->m_ssl);
  return 1;
}

bool SecureSocket::showCertificate() const
{
  X509 *cert;
  char *line;

  // get the server's certificate
  cert = SSL_get_peer_certificate(m_ssl->m_ssl);
  if (cert != nullptr) {
    line = X509_NAME_oneline(X509_get_subject_name(cert), nullptr, 0);
    LOG_INFO("server tls certificate info: %s", line);
    OPENSSL_free(line);
    X509_free(cert);
  } else {
    SslLogger::logError("server has no tls certificate");
    return false;
  }

  return true;
}

int SecureSocket::checkResult(int status, int &retry)
{
  // ssl errors are a little quirky. the "want" errors are normal and
  // should result in a retry.
  const int errorCode = SSL_get_error(m_ssl->m_ssl, status);
  switch (errorCode) {
  case SSL_ERROR_NONE:
    retry = 0;
    // operation completed
    break;

  case SSL_ERROR_ZERO_RETURN:
    // connection closed
    isFatal(true);
    LOG_DEBUG("tls connection closed");
    break;

  case SSL_ERROR_WANT_READ:
    setReadable(true);
    retry++;
    LOG_VERBOSE("want to read, error=%d, attempt=%d", errorCode, retry);
    break;

  case SSL_ERROR_WANT_WRITE:
    // SSL_write() bypasses writeSocket(), so reset the poll hint ourselves.
    ARCH->resetPollWriteOnSocket(getSocket());
    setWritable(true);
    retry++;
    LOG_VERBOSE("want to write, error=%d, attempt=%d", errorCode, retry);
    break;

  case SSL_ERROR_WANT_CONNECT:
    retry++;
    LOG_VERBOSE("want to connect, error=%d, attempt=%d", errorCode, retry);
    break;

  case SSL_ERROR_WANT_ACCEPT:
    retry++;
    LOG_VERBOSE("want to accept, error=%d, attempt=%d", errorCode, retry);
    break;

  case SSL_ERROR_SYSCALL:
    LOG_ERR("tls error occurred (system call failure)");
    if (ERR_peek_error() == 0) {
      if (status == 0) {
        LOG_ERR("eof violates tls protocol");
      } else if (status == -1) {
        // underlying socket I/O reproted an error
        try {
          ARCH->throwErrorOnSocket(getSocket());
        } catch (ArchNetworkException &e) {
          LOG_ERR("%s", e.what());
        }
      }
    }

    isFatal(true);
    break;

  case SSL_ERROR_SSL:
    LOG_ERR("tls error occurred (generic failure)");
    isFatal(true);
    break;

  default:
    LOG_ERR("tls error occurred (unknown failure)");
    isFatal(true);
    break;
  }

  if (isFatal()) {
    retry = 0;
    SslLogger::logError();
    disconnect();
  }
  return errorCode;
}

ISocketMultiplexerJob *SecureSocket::serviceWriteRetry(ISocketMultiplexerJob *job, bool read, bool write, bool error)
{
  Lock lock(&getMutex());
  if (error) {
    isFatal(true);
    disconnect();
    return nullptr;
  }
  if (!(m_writeNeedsRead ? read : write)) {
    return job;
  }
  if (doWrite() == JobResult::Break) {
    return nullptr;
  }
  return newJob();
}

void SecureSocket::disconnect()
{
  using enum EventTypes;
  sendEvent(SocketDisconnected);
  sendEvent(StreamInputShutdown);
}

bool SecureSocket::verifyCertFingerprint(const QString &FingerprintDatabasePath) const
{
  const auto cert = SSL_get_peer_certificate(m_ssl->m_ssl);
  const auto sha256 = deskflow::sslCertFingerprint(cert, QCryptographicHash::Sha256);

  if (cert)
    X509_free(cert);

  if (!sha256.isValid())
    return false;

  const auto fingerprint = deskflow::formatSSLFingerprint(sha256.data, false);
  LOG_DEBUG("peer fingerprint: %s", qPrintable(fingerprint));
  ipcSendToClient("peerFingerprint", fingerprint);

  QFile file(FingerprintDatabasePath);

  FingerprintDatabase db;
  db.read(FingerprintDatabasePath);
  const bool emptyDB = db.fingerprints().empty();

  const auto &path = FingerprintDatabasePath;
  if (file.exists() && emptyDB) {
    LOG_ERR("failed to open trusted fingerprints file: %s", qPrintable(path));
    return false;
  }

  if (!emptyDB) {
    LOG_DEBUG("read %d fingerprint(s) from file: %s", db.fingerprints().size(), qPrintable(path));
  }

  if (!db.isTrusted(sha256)) {
    LOG_WARN("fingerprint does not match trusted fingerprint");
    return false;
  }

  LOG_DEBUG("fingerprint matches trusted fingerprint");
  return true;
}

ISocketMultiplexerJob *SecureSocket::serviceConnect(ISocketMultiplexerJob *const, bool, bool, bool)
{
  Lock lock(&getMutex());

  // reset flags so checkResult can set them based on what SSL needs
  setReadable(false);
  setWritable(false);

  int status = 0;
#if defined(Q_OS_WIN)
  status = secureConnect(static_cast<int>(getSocket()->m_socket));
#else
  status = secureConnect(getSocket()->m_fd);
#endif

  // If status < 0, error happened
  if (status < 0) {
    return nullptr;
  }

  // If status > 0, success
  if (status > 0) {
    setReadable(true);
    setWritable(true);
    sendEvent(EventTypes::DataSocketSecureConnected);
    return newJob();
  }

  // Retry case. Ensure we poll for what we need.
  // If checkResult didn't set anything, default to what we were doing.
  if (!isReadable() && !isWritable()) {
    setWritable(true);
  }

  return new TSocketMultiplexerMethodJob<SecureSocket>(
      this, &SecureSocket::serviceConnect, getSocket(), isReadable(), isWritable()
  );
}

ISocketMultiplexerJob *SecureSocket::serviceAccept(ISocketMultiplexerJob *const, bool, bool, bool)
{
  Lock lock(&getMutex());

  // reset flags so checkResult can set them based on what SSL needs
  setReadable(false);
  setWritable(false);

  int status = 0;
#if defined(Q_OS_WIN)
  status = secureAccept(static_cast<int>(getSocket()->m_socket));
#else
  status = secureAccept(getSocket()->m_fd);
#endif
  // If status < 0, error happened
  if (status < 0) {
    sendEvent(EventTypes::ClientListenerDisconnectedOnAccept);
    return nullptr;
  }

  // If status > 0, success
  if (status > 0) {
    setReadable(true);
    setWritable(true);
    sendEvent(EventTypes::ClientListenerAccepted);
    return newJob();
  }

  // Retry case. Ensure we poll for what we need.
  if (!isReadable() && !isWritable()) {
    setReadable(true);
  }

  return new TSocketMultiplexerMethodJob<SecureSocket>(
      this, &SecureSocket::serviceAccept, getSocket(), isReadable(), isWritable()
  );
}

void SecureSocket::handleTCPConnected(const Event &)
{
  if (getSocket() == nullptr) {
    LOG_DEBUG("disregarding stale connect event");
    return;
  }
  secureConnect();
}
