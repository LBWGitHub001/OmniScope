#include "stayon/ws_server.hpp"

#include "stayon/pty_manager.hpp"

#include <QCryptographicHash>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTcpSocket>

namespace stayon
{
namespace
{

bool IsAllowedPeer(const QHostAddress & raw)
{
  if (raw.isLoopback()) return true;
  bool ok = false;
  const quint32 ip = raw.toIPv4Address(&ok);
  if (!ok) return false;
  // RFC1918: 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 127.0.0.0/8
  if ((ip & 0xFF000000U) == 0x7F000000U) return true;
  if ((ip & 0xFF000000U) == 0x0A000000U) return true;
  if ((ip & 0xFFF00000U) == 0xAC100000U) return true;
  if ((ip & 0xFFFF0000U) == 0xC0A80000U) return true;
  return false;
}

}  // namespace

WsServer::WsServer(PtyManager * pty, quint16 port, QObject * parent)
    : QTcpServer(parent), pty_(pty), port_(port)
{
  connect(pty_, &PtyManager::sessionOutput, this, &WsServer::OnPtyOutput);
  connect(pty_, &PtyManager::sessionExited, this, &WsServer::OnPtyExited);
}

bool WsServer::Start()
{
  error_.clear();
  if (!listen(QHostAddress::AnyIPv4, port_)) {
    error_ = errorString();
    return false;
  }
  return true;
}

void WsServer::Stop() { close(); }

void WsServer::incomingConnection(qintptr fd)
{
  auto * sock = new QTcpSocket(this);
  if (!sock->setSocketDescriptor(fd)) {
    sock->deleteLater();
    return;
  }
  if (!IsAllowedPeer(sock->peerAddress())) {
    sock->write("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    sock->flush();
    sock->disconnectFromHost();
    sock->deleteLater();
    return;
  }
  Client c;
  c.sock = sock;
  clients_.insert(sock, c);
  connect(sock, &QTcpSocket::readyRead, this, [this, sock]() { OnReadyRead(sock); });
  connect(sock, &QTcpSocket::disconnected, this, [this, sock]() { OnDisconnected(sock); });
}

void WsServer::OnReadyRead(QTcpSocket * sock)
{
  auto it = clients_.find(sock);
  if (it == clients_.end()) return;
  it.value().rx.append(sock->readAll());
  if (!it.value().upgraded) {
    if (!HandleHandshake(it.value())) return;
  }
  HandleFrames(it.value());
}

void WsServer::OnDisconnected(QTcpSocket * sock)
{
  clients_.remove(sock);
  sock->deleteLater();
  emit clientsChanged(clients_.size());
}

bool WsServer::HandleHandshake(Client & c)
{
  const int sep = c.rx.indexOf("\r\n\r\n");
  if (sep < 0) {
    if (c.rx.size() > 16384) c.sock->disconnectFromHost();
    return false;
  }
  const QByteArray head = c.rx.left(sep);
  c.rx.remove(0, sep + 4);

  const QList<QByteArray> lines = head.split('\n');
  if (lines.isEmpty()) {
    c.sock->disconnectFromHost();
    return false;
  }
  const QList<QByteArray> req = lines[0].trimmed().split(' ');
  if (req.size() < 2 || req[0] != "GET") {
    c.sock->disconnectFromHost();
    return false;
  }
  const QString path = QString::fromUtf8(req[1]);
  const QRegularExpression re(QStringLiteral("^/v1/pty/([0-9a-fA-F]+)/ws(?:\\?.*)?$"));
  const QRegularExpressionMatch m = re.match(path);
  if (!m.hasMatch()) {
    c.sock->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    c.sock->disconnectFromHost();
    return false;
  }
  const QString sid = m.captured(1);
  if (!pty_->Exists(sid)) {
    c.sock->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    c.sock->disconnectFromHost();
    return false;
  }

  QByteArray ws_key;
  for (int i = 1; i < lines.size(); ++i) {
    const QByteArray line = lines[i].trimmed();
    const int colon = line.indexOf(':');
    if (colon < 0) continue;
    if (line.left(colon).trimmed().toLower() == "sec-websocket-key") {
      ws_key = line.mid(colon + 1).trimmed();
    }
  }
  if (ws_key.isEmpty()) {
    c.sock->write("HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    c.sock->disconnectFromHost();
    return false;
  }

  const QByteArray accept_src =
      ws_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  const QByteArray accept =
      QCryptographicHash::hash(accept_src, QCryptographicHash::Sha1).toBase64();

  QByteArray resp;
  resp += "HTTP/1.1 101 Switching Protocols\r\n";
  resp += "Upgrade: websocket\r\n";
  resp += "Connection: Upgrade\r\n";
  resp += "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
  c.sock->write(resp);
  c.sock->flush();

  c.session_id = sid;
  c.upgraded = true;
  emit clientsChanged(clients_.size());

  const QByteArray replay = pty_->ReplayBuffer(sid);
  if (!replay.isEmpty()) {
    SendFrame(c.sock, 0x2, replay);
  }
  if (!pty_->IsAlive(sid)) {
    QJsonObject o;
    o.insert("type", "exit");
    o.insert("code", pty_->ExitCode(sid));
    SendFrame(c.sock, 0x1, QJsonDocument(o).toJson(QJsonDocument::Compact));
  }
  return true;
}

void WsServer::HandleFrames(Client & c)
{
  while (c.rx.size() >= 2) {
    const quint8 b0 = static_cast<quint8>(c.rx[0]);
    const quint8 b1 = static_cast<quint8>(c.rx[1]);
    const quint8 opcode = b0 & 0x0F;
    const bool masked = (b1 & 0x80) != 0;
    quint64 len = b1 & 0x7F;
    int offset = 2;

    if (len == 126) {
      if (c.rx.size() < 4) return;
      len = (static_cast<quint64>(static_cast<quint8>(c.rx[2])) << 8) |
            static_cast<quint64>(static_cast<quint8>(c.rx[3]));
      offset = 4;
    } else if (len == 127) {
      if (c.rx.size() < 10) return;
      len = 0;
      for (int i = 0; i < 8; ++i) {
        len = (len << 8) | static_cast<quint64>(static_cast<quint8>(c.rx[2 + i]));
      }
      offset = 10;
    }
    if (len > kMaxFrameBytes) {
      SendFrame(c.sock, 0x8, {});
      c.sock->disconnectFromHost();
      return;
    }
    const int mask_bytes = masked ? 4 : 0;
    if (static_cast<quint64>(c.rx.size()) <
        static_cast<quint64>(offset + mask_bytes) + len) {
      return;
    }

    QByteArray mask;
    if (masked) {
      mask = c.rx.mid(offset, 4);
      offset += 4;
    }
    QByteArray payload = c.rx.mid(offset, static_cast<int>(len));
    c.rx.remove(0, offset + static_cast<int>(len));
    if (masked) {
      for (int i = 0; i < payload.size(); ++i) {
        payload[i] = payload[i] ^ mask[i % 4];
      }
    }

    if (opcode == 0x8) {  // Close
      SendFrame(c.sock, 0x8, {});
      c.sock->disconnectFromHost();
      return;
    }
    if (opcode == 0x9) {  // Ping
      SendFrame(c.sock, 0xA, payload);
      continue;
    }
    if (opcode == 0xA) {  // Pong
      continue;
    }
    if (opcode == 0x2) {  // Binary -> PTY stdin
      pty_->WriteInput(c.session_id, payload);
    } else if (opcode == 0x1) {  // Text -> JSON control
      const QJsonObject o = QJsonDocument::fromJson(payload).object();
      const QString type = o.value("type").toString();
      if (type == QLatin1String("resize")) {
        pty_->Resize(c.session_id, o.value("cols").toInt(120),
                     o.value("rows").toInt(40));
      } else if (type == QLatin1String("input")) {
        pty_->WriteInput(c.session_id, o.value("data").toString().toUtf8());
      }
    }
  }
}

void WsServer::SendFrame(QTcpSocket * sock, quint8 opcode,
                         const QByteArray & payload)
{
  QByteArray frame;
  frame.append(static_cast<char>(0x80 | (opcode & 0x0F)));
  const quint64 len = static_cast<quint64>(payload.size());
  if (len <= 125) {
    frame.append(static_cast<char>(len));
  } else if (len <= 65535) {
    frame.append(static_cast<char>(126));
    frame.append(static_cast<char>((len >> 8) & 0xFF));
    frame.append(static_cast<char>(len & 0xFF));
  } else {
    frame.append(static_cast<char>(127));
    for (int i = 7; i >= 0; --i) {
      frame.append(static_cast<char>((len >> (i * 8)) & 0xFF));
    }
  }
  frame.append(payload);
  sock->write(frame);
}

void WsServer::OnPtyOutput(const QString & id, const QByteArray & data)
{
  for (auto it = clients_.constBegin(); it != clients_.constEnd(); ++it) {
    if (it.value().upgraded && it.value().session_id == id) {
      SendFrame(it.value().sock, 0x2, data);
    }
  }
}

void WsServer::OnPtyExited(const QString & id, int exit_code)
{
  QJsonObject o;
  o.insert("type", "exit");
  o.insert("code", exit_code);
  const QByteArray msg = QJsonDocument(o).toJson(QJsonDocument::Compact);
  for (auto it = clients_.constBegin(); it != clients_.constEnd(); ++it) {
    if (it.value().upgraded && it.value().session_id == id) {
      SendFrame(it.value().sock, 0x1, msg);
    }
  }
}

}  // namespace stayon
