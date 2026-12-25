#include "common_encryption.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>
#include "base/byte_utils.h"
#include "box_types.h"
#include "media/foundation/media_errors.h"

namespace ave::isobmff {
namespace {
using media::ERROR_MALFORMED;
using media::ERROR_UNSUPPORTED;

bool FindChild(DataSourceBase* source,
               const BoxHeader& parent,
               uint32_t type,
               BoxHeader& child,
               off64_t skip = 0) {
  const auto end = parent.offset + parent.size;
  if (skip > parent.data_size()) {
    return false;
  }
  for (auto pos = parent.data_offset() + skip; end - pos >= 8;
       pos += child.size) {
    if (ReadBoxHeader(source, pos, &child) != OK || child.size > end - pos) {
      return false;
    }
    if (child.type == type) {
      return true;
    }
  }
  return false;
}

// tenc (after the full-box header) and seig use the same fields.
status_t ParseProtection(std::span<const uint8_t> data,
                         uint32_t scheme,
                         SampleProtection& entry) {
  if (data.size() < 20 || data[0] || data[2] > 1) {
    return ERROR_MALFORMED;
  }
  const bool cbcs = scheme == FourCC('c', 'b', 'c', 's');
  const bool patterned = cbcs || scheme == FourCC('c', 'e', 'n', 's');
  const bool cbc = cbcs || scheme == FourCC('c', 'b', 'c', '1');
  if ((!cbc && !patterned && scheme != FourCC('c', 'e', 'n', 'c')) ||
      (data[1] && !patterned)) {
    return ERROR_UNSUPPORTED;
  }
  entry.encrypted = data[2] == 1;
  entry.iv_size = data[3];
  auto& defaults = entry.defaults;
  defaults.mode =
      cbc ? media::CryptoInfo::Mode::kAesCbc : media::CryptoInfo::Mode::kAesCtr;
  defaults.encrypt_blocks = data[1] >> 4;
  defaults.skip_blocks = data[1] & 15;
  std::copy_n(data.begin() + 4, 16, defaults.kid.begin());
  if (!entry.encrypted) {
    return entry.iv_size ? ERROR_MALFORMED : status_t{OK};
  }
  if (cbcs && !entry.iv_size) {
    if (data.size() < 21 || (data[20] != 8 && data[20] != 16) ||
        data.size() < size_t{21} + data[20]) {
      return ERROR_MALFORMED;
    }
    std::copy_n(data.begin() + 21, data[20], defaults.iv.begin());
  } else if (entry.iv_size != 16 && (cbc || entry.iv_size != 8)) {
    return ERROR_MALFORMED;
  }
  return OK;
}
}  // namespace

status_t ReadProtection(DataSourceBase* source,
                        off64_t alternate_size,
                        const BoxHeader& entry,
                        uint32_t& type,
                        Protection& protection) {
  BoxHeader sinf{}, frma{}, schm{}, schi{}, tenc{};
  const bool video = type == FourCC('e', 'n', 'c', 'v');
  uint32_t scheme = 0;
  if (!FindChild(source, entry, FourCC('s', 'i', 'n', 'f'), sinf,
                 video ? 78 : 28) ||
      !FindChild(source, sinf, FourCC('f', 'r', 'm', 'a'), frma) ||
      frma.data_size() < 4 || !source->GetUInt32(frma.data_offset(), &type) ||
      !FindChild(source, sinf, FourCC('s', 'c', 'h', 'm'), schm) ||
      schm.data_size() < 12 ||
      !source->GetUInt32(schm.data_offset() + 4, &scheme) ||
      !FindChild(source, sinf, FourCC('s', 'c', 'h', 'i'), schi) ||
      !FindChild(source, schi, FourCC('t', 'e', 'n', 'c'), tenc) ||
      tenc.data_size() < 24) {
    return ERROR_MALFORMED;
  }
  std::array<uint8_t, 41> data{};
  const auto size = std::min<off64_t>(tenc.data_size(), 41);
  if (source->ReadAt(tenc.data_offset(), data.data(), size) != size) {
    return media::ERROR_IO;
  }
  if (data[0] > 1 || (!data[0] && data[5])) {
    return ERROR_UNSUPPORTED;
  }
  // A clear lead can use a second description identical except for sinf.
  BoxHeader clear{};
  if (alternate_size >= 8 && entry.data_size() <= 65536 &&
      ReadBoxHeader(source, entry.offset + entry.size, &clear) == OK &&
      clear.size <= alternate_size && clear.type == type &&
      clear.data_size() == entry.data_size() - sinf.size) {
    std::vector<uint8_t> original(static_cast<size_t>(entry.data_size()));
    std::vector<uint8_t> alternate(static_cast<size_t>(clear.data_size()));
    if (source->ReadAt(entry.data_offset(), original.data(), original.size()) !=
            entry.data_size() ||
        source->ReadAt(clear.data_offset(), alternate.data(),
                       alternate.size()) != clear.data_size()) {
      return media::ERROR_IO;
    }
    // The child lies within the 64 KiB entry bound above, even on 32-bit hosts.
    const auto start =
        original.begin() +
        static_cast<std::ptrdiff_t>(sinf.offset - entry.data_offset());
    original.erase(start, start + static_cast<std::ptrdiff_t>(sinf.size));
    protection.has_clear_alternate = original == alternate;
  }
  protection.scheme = scheme;
  return ParseProtection(std::span(data).first(size).subspan(4), scheme,
                         protection.tenc);
}

status_t ReadPssh(DataSourceBase* source,
                  const BoxHeader& box,
                  std::vector<media::DrmInitData::SchemeData>& schemes) {
  if (box.data_size() < 24 || box.size > 1024 * 1024) {
    return ERROR_MALFORMED;
  }
  media::DrmInitData::SchemeData scheme;
  scheme.data.resize(box.size);
  if (source->ReadAt(box.offset, scheme.data.data(), box.size) != box.size) {
    return media::ERROR_IO;
  }
  const auto* data = scheme.data.data() + box.header_size;
  if (data[0] > 1) {
    return OK;
  }
  std::copy_n(data + 4, 16, scheme.uuid.begin());
  const int64_t offset =
      data[0] == 1 ? 24 + int64_t{16} * base::U32_AT(data + 20) : 20;
  if (offset + 4 > box.data_size() ||
      base::U32_AT(data + offset) != box.data_size() - offset - 4) {
    return ERROR_MALFORMED;
  }
  // Rotating streams may carry a small PSSH per period. Bound their
  // combined size to the previous budget of 32 one-MiB boxes.
  size_t bytes = scheme.data.size();
  for (const auto& existing : schemes) {
    if (existing == scheme) {
      return OK;
    }
    bytes += existing.data.size();
  }
  if (schemes.size() >= 4096 || bytes > 32 * 1024 * 1024) {
    return ERROR_UNSUPPORTED;
  }
  schemes.push_back(std::move(scheme));
  return OK;
}

bool EncryptionBoxes::Add(DataSourceBase* source, const BoxHeader& box) {
  switch (box.type) {
    case FourCC('s', 'g', 'p', 'd'):
    case FourCC('s', 'b', 'g', 'p'): {
      uint32_t grouping = 0;
      if (box.data_size() < 8 ||
          !source->GetUInt32(box.data_offset() + 4, &grouping)) {
        return false;
      }
      if (grouping == FourCC('s', 'e', 'i', 'g')) {
        auto& table = box.type == FourCC('s', 'g', 'p', 'd') ? sgpd : sbgp;
        if (table.size) {
          return false;
        }
        table = box;
      }
      break;
    }
    case FourCC('s', 'e', 'n', 'c'):
      senc = box;
      break;
    case FourCC('s', 'a', 'i', 'z'):
      saiz = box;
      break;
    case FourCC('s', 'a', 'i', 'o'):
      saio = box;
      break;
    default:
      break;
  }
  return true;
}

namespace {
constexpr size_t kMaxEncryptionBytes = 64 * 1024 * 1024;

bool ReadGroupTable(DataSourceBase* source,
                    const BoxHeader& box,
                    std::vector<uint8_t>& bytes) {
  if (box.data_size() < 12 || box.data_size() > 16 * 1024 * 1024) {
    return false;
  }
  bytes.resize(box.data_size());
  return source->ReadAt(box.data_offset(), bytes.data(), bytes.size()) ==
         box.data_size();
}

status_t ReadDescriptions(DataSourceBase* source,
                          const BoxHeader& box,
                          uint32_t scheme,
                          std::vector<SampleProtection>& entries,
                          uint32_t& fallback) {
  std::vector<uint8_t> bytes;
  if (!ReadGroupTable(source, box, bytes)) {
    return ERROR_MALFORMED;
  }
  const auto version = bytes.front();
  const size_t header = 12 + 4 * version;
  if (version > 2 || bytes.size() < header) {
    return ERROR_MALFORMED;
  }
  const auto length = version ? base::U32_AT(bytes.data() + 8) : 20U;
  fallback = version == 2 ? base::U32_AT(bytes.data() + 12) : 0;
  const auto count = base::U32_AT(bytes.data() + header - 4);
  if (count > 65535 || fallback > count) {
    return ERROR_MALFORMED;
  }
  auto rest = std::span<const uint8_t>(bytes).subspan(header);
  for (uint32_t i = 0; i < count; ++i) {
    auto size = length;
    if (!size) {
      if (rest.size() < 4) {
        return ERROR_MALFORMED;
      }
      size = base::U32_AT(rest.data());
      rest = rest.subspan(4);
    }
    if (size > rest.size()) {
      return ERROR_MALFORMED;
    }
    const auto err =
        ParseProtection(rest.first(size), scheme, entries.emplace_back());
    if (err != OK) {
      return err;
    }
    rest = rest.subspan(size);
  }
  return rest.empty() ? status_t{OK} : ERROR_MALFORMED;
}

// Track descriptions survive fragment boundaries. Fragment-local indices
// start at 0x10001 and must never leak into the following traf.
struct SampleGroups {
  std::vector<SampleProtection> local;
  std::vector<const SampleProtection*> samples;

  status_t Read(DataSourceBase* source,
                const EncryptionBoxes& boxes,
                Protection& track,
                size_t count) {
    uint32_t fallback = 0;
    if (boxes.sgpd.size) {
      const auto err =
          ReadDescriptions(source, boxes.sgpd, track.scheme,
                           boxes.fragment ? local : track.groups,
                           boxes.fragment ? fallback : track.default_group);
      if (err != OK) {
        return err;
      }
    }
    const auto* defaults = fallback ? &local[fallback - 1]
                           : track.default_group
                               ? &track.groups[track.default_group - 1]
                               : &track.tenc;
    if (!boxes.sbgp.size) {
      if (defaults != &track.tenc) {
        samples.assign(count, defaults);
      }
      return OK;
    }
    std::vector<uint8_t> bytes;
    if (!ReadGroupTable(source, boxes.sbgp, bytes) || bytes.front() > 1) {
      return ERROR_MALFORMED;
    }
    const size_t header = bytes.front() ? 16 : 12;
    if (bytes.size() < header ||
        base::U32_AT(bytes.data() + header - 4) * uint64_t{8} !=
            bytes.size() - header) {
      return ERROR_MALFORMED;
    }
    samples.reserve(count);
    for (size_t pos = header; pos < bytes.size(); pos += 8) {
      const auto run = base::U32_AT(bytes.data() + pos);
      auto index = base::U32_AT(bytes.data() + pos + 4);
      if (!run || run > count - samples.size()) {
        return ERROR_MALFORMED;
      }
      const auto* entry = defaults;
      if (index) {
        const auto& groups = index >= 0x10000 ? local : track.groups;
        if (index >= 0x10000) {
          index -= 0x10000;
        }
        if (!index || index > groups.size()) {
          return ERROR_MALFORMED;
        }
        entry = &groups[index - 1];
      }
      samples.insert(samples.end(), run, entry);
    }
    samples.resize(count, defaults);
    return OK;
  }
};

// saio is absolute in stbl and relative to
// the track fragment's base data offset in traf.
status_t ReadAuxiliary(DataSourceBase* source,
                       const EncryptionBoxes& boxes,
                       off64_t base_offset,
                       uint32_t scheme,
                       size_t count,
                       std::vector<uint8_t>& sizes,
                       std::vector<uint8_t>& bytes) {
  const auto& z = boxes.saiz;
  const auto& o = boxes.saio;
  uint32_t flags = 0;
  uint32_t version_flags = 0;
  if (z.data_size() < 9 || o.data_size() < 12 ||
      !source->GetUInt32(z.data_offset(), &flags) ||
      !source->GetUInt32(o.data_offset(), &version_flags) || flags > 1 ||
      (version_flags & 0xffffff) != flags || (version_flags >> 24) > 1) {
    return ERROR_MALFORMED;
  }
  const int header = flags ? 12 : 4;
  const bool wide = (version_flags >> 24) == 1;
  if (z.data_size() < header + 5 || o.data_size() < header + (wide ? 12 : 8)) {
    return ERROR_MALFORMED;
  }
  if (flags) {
    uint64_t type = 0, offset_type = 0;
    if (!source->GetUInt64(z.data_offset() + 4, &type) ||
        !source->GetUInt64(o.data_offset() + 4, &offset_type) ||
        type != offset_type ||
        ((type >> 32) != scheme &&
         (type >> 32) != FourCC('c', 'e', 'n', 'c'))) {
      return ERROR_UNSUPPORTED;
    }
  }
  const auto pos = z.data_offset() + header;
  uint8_t fixed = 0;
  uint32_t records = 0, offsets = 0;
  if (source->ReadAt(pos, &fixed, 1) != 1 ||
      !source->GetUInt32(pos + 1, &records) || records != count ||
      !source->GetUInt32(o.data_offset() + header, &offsets)) {
    return ERROR_MALFORMED;
  }
  const int width = wide ? 8 : 4;
  if (!offsets || (offsets != 1 && offsets != boxes.group_samples.size()) ||
      offsets > (o.data_size() - header - 4) / width) {
    return ERROR_MALFORMED;
  }
  sizes.resize(count, fixed);
  if (!fixed && (z.data_size() - header - 5 != records ||
                 !std::cmp_equal(source->ReadAt(pos + 5, sizes.data(), count),
                                 records))) {
    return ERROR_MALFORMED;
  }
  off64_t length = 0;
  if (source->GetSize(&length) != OK || base_offset < 0 ||
      length < base_offset) {
    return ERROR_MALFORMED;
  }
  auto remaining = std::span(sizes);
  auto at = o.data_offset() + header + 4;
  for (uint32_t i = 0; i < offsets; ++i, at += width) {
    const auto group = offsets == 1 ? count : boxes.group_samples[i];
    uint64_t relative = 0;
    if (group > remaining.size() ||
        !source->GetUInt64Var(at, &relative, width) ||
        std::cmp_greater(relative, length - base_offset)) {
      return ERROR_MALFORMED;
    }
    const auto start = base_offset + static_cast<off64_t>(relative);
    size_t size = 0;
    for (auto item : remaining.first(group)) {
      size += item;
    }
    remaining = remaining.subspan(group);
    if (std::cmp_greater(size, length - start) ||
        size > kMaxEncryptionBytes - bytes.size()) {
      return ERROR_MALFORMED;
    }
    const auto previous = bytes.size();
    bytes.resize(previous + size);
    if (size &&
        !std::cmp_equal(source->ReadAt(start, bytes.data() + previous, size),
                        size)) {
      return media::ERROR_IO;
    }
  }
  return remaining.empty() ? status_t{OK} : ERROR_MALFORMED;
}
}  // namespace

status_t ReadEncryption(DataSourceBase* source,
                        const EncryptionBoxes& boxes,
                        off64_t base_offset,
                        Protection& protection,
                        size_t count,
                        std::vector<SampleCrypto>& samples) {
  const auto& senc = boxes.senc;
  if (!protection.scheme) {
    return senc.size ? ERROR_UNSUPPORTED : status_t{OK};
  }
  if (count > 2'000'000) {
    return ERROR_MALFORMED;
  }
  SampleGroups groups;
  if (const auto err = groups.Read(source, boxes, protection, count);
      err != OK) {
    return err;
  }
  std::vector<uint8_t> bytes, sizes;
  uint32_t flags = 0;
  if (senc.size) {
    uint32_t records = 0;
    if (senc.data_size() < 8 ||
        std::cmp_greater(senc.data_size(), kMaxEncryptionBytes) ||
        !source->GetUInt32(senc.data_offset(), &flags) ||
        !source->GetUInt32(senc.data_offset() + 4, &records) ||
        records != count) {
      return ERROR_MALFORMED;
    }
    if (flags != 0 && flags != 2) {
      return ERROR_UNSUPPORTED;
    }
    bytes.resize(senc.data_size() - 8);
    if (!bytes.empty() &&
        !std::cmp_equal(
            source->ReadAt(senc.data_offset() + 8, bytes.data(), bytes.size()),
            bytes.size())) {
      return media::ERROR_IO;
    }
  } else if (count && (boxes.saiz.size || boxes.saio.size)) {
    const auto err = ReadAuxiliary(source, boxes, base_offset,
                                   protection.scheme, count, sizes, bytes);
    if (err != OK) {
      return err;
    }
  }
  if (groups.samples.empty() && protection.tenc.encrypted &&
      !protection.tenc.iv_size && bytes.empty() && !flags && count) {
    samples.assign(
        count, std::make_shared<media::CryptoInfo>(protection.tenc.defaults));
    return OK;
  }
  auto rest = std::span<const uint8_t>(bytes);
  for (size_t i = 0; i < count; ++i) {
    const auto& entry =
        groups.samples.empty() ? protection.tenc : *groups.samples[i];
    const size_t length = sizes.empty() ? rest.size() : sizes[i];
    if (length > rest.size() || length < entry.iv_size) {
      return ERROR_MALFORMED;
    }
    if (!entry.encrypted) {
      if (flags == 2) {
        if (length < 2 || base::U16_AT(rest.data()) != 0) {
          return ERROR_MALFORMED;
        }
        rest = rest.subspan(2);
      } else if (!sizes.empty() && length) {
        return ERROR_MALFORMED;
      }
      samples.push_back(nullptr);
      continue;
    }
    auto record = rest.first(length);
    auto info = std::make_shared<media::CryptoInfo>(entry.defaults);
    std::copy_n(record.begin(), entry.iv_size, info->iv.begin());
    record = record.subspan(entry.iv_size);
    if (flags == 2 || (!sizes.empty() && !record.empty())) {
      if (record.size() < 2) {
        return ERROR_MALFORMED;
      }
      const uint16_t subs = base::U16_AT(record.data());
      record = record.subspan(2);
      if (subs > record.size() / 6) {
        return ERROR_MALFORMED;
      }
      for (uint16_t j = 0; j < subs; ++j) {
        info->subsamples.push_back(
            {.clear_bytes = base::U16_AT(record.data()),
             .encrypted_bytes = base::U32_AT(record.data() + 2)});
        record = record.subspan(6);
      }
    }
    if (!sizes.empty() && !record.empty()) {
      return ERROR_MALFORMED;
    }
    rest = rest.subspan(length - record.size());
    samples.push_back(std::move(info));
  }
  return rest.empty() ? status_t{OK} : ERROR_MALFORMED;
}
}  // namespace ave::isobmff
