// SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
#pragma once

#include "deskflow/OptionTypes.h"

#include <QCryptographicHash>
#include <QtEndian>

#include <algorithm>
#include <string_view>

namespace deskflow::clipboard {

// Append to the initial DSOP only. Older clients ignore unknown option pairs.
// Use 16-bit values so legacy parsers scanning by word cannot interpret a
// digest word as a four-character option ID. Include every serialized format.
inline constexpr size_t bitmapOfferWords = 32; // SHA-256, 16 (option, uint16) pairs
inline OptionsList bitmapOffer(std::string_view wire)
{
  const auto digest = QCryptographicHash::hash(QByteArrayView(wire.data(), wire.size()), QCryptographicHash::Sha256);
  OptionsList offer;
  for (int i = 0; i < digest.size(); i += 2) {
    offer.push_back(kOptionBitmapResume);
    offer.push_back(qFromBigEndian<quint16>(digest.constData() + i));
  }
  return offer;
}

inline bool hasBitmapOffer(const OptionsList &options)
{
  if (options.size() < bitmapOfferWords)
    return false;
  for (size_t i = options.size() - bitmapOfferWords; i < options.size(); i += 2) {
    if (options[i] != kOptionBitmapResume)
      return false;
  }
  return true;
}

inline bool matchesBitmapOffer(const OptionsList &options, std::string_view wire)
{
  const auto offer = bitmapOffer(wire);
  return options.size() >= offer.size() && std::equal(offer.rbegin(), offer.rend(), options.rbegin());
}

} // namespace deskflow::clipboard
