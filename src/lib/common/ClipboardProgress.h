// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include <QString>
#include <QStringList>
#include <optional>

namespace deskflow {

//! A local IPC snapshot. Neither clipboard data nor its source is exposed.
struct ClipboardProgress
{
  static constexpr auto command = "clipboardProgress";
  static constexpr qint64 interrupted = -1;
  quint64 token;
  bool sending;
  qint64 done;
  qint64 total;

  //! @return Local transfer ID, direction and byte counts for the GUI.
  QString toIpc() const
  {
    return QStringLiteral("%1|%2|%3|%4").arg(token).arg(sending ? 1 : 0).arg(done).arg(total);
  }

  /**
   * @param[in] args Local IPC fields, excluding the command.
   * @return A validated update, or no value on malformed input.
   */
  static std::optional<ClipboardProgress> fromIpc(const QString &args)
  {
    const auto fields = args.split('|');
    if (fields.size() != 4 || (fields[1] != "1" && fields[1] != "0"))
      return std::nullopt;
    bool ok = false;
    const auto id = fields[0].toULongLong();
    const auto bytes = fields[2].toLongLong(&ok);
    const auto size = fields[3].toLongLong();
    if (!ok || !id || size <= 0 || bytes < interrupted || bytes > size)
      return std::nullopt;
    return ClipboardProgress{id, fields[1] == "1", bytes, size};
  }
};

} // namespace deskflow
