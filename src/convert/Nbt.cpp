#include "convert/Nbt.h"

#include <miniz.h>

#include <cstdlib>
#include <cstring>

namespace mcrt::nbt {

const Value* Value::get(std::string_view key) const {
  if (tag != TagCompound) return nullptr;
  for (auto& [k, v] : compound)
    if (k == key) return &v;
  return nullptr;
}

int64_t Value::num(std::string_view key, int64_t def) const {
  const Value* v = get(key);
  if (!v) return def;
  if (v->tag >= TagByte && v->tag <= TagLong) return v->i;
  if (v->tag == TagFloat || v->tag == TagDouble) return int64_t(v->d);
  return def;
}

std::string Value::str(std::string_view key, const std::string& def) const {
  const Value* v = get(key);
  return (v && v->tag == TagString) ? v->s : def;
}

// ---------------------------------------------------------------------------------- lectura
namespace {
struct Reader {
  const uint8_t* p;
  size_t         n, pos = 0;
  bool           ok = true;

  bool need(size_t k) {
    if (pos + k > n) ok = false;
    return ok;
  }
  uint64_t be(int bytes) {
    if (!need(size_t(bytes))) return 0;
    uint64_t v = 0;
    for (int k = 0; k < bytes; ++k) v = (v << 8) | p[pos + k];
    pos += size_t(bytes);
    return v;
  }
  std::string string() {
    size_t len = size_t(be(2));
    if (!need(len)) return {};
    std::string s(reinterpret_cast<const char*>(p + pos), len);
    pos += len;
    return s;
  }
  int32_t count() {
    int32_t c = int32_t(uint32_t(be(4)));
    if (c < 0) c = 0;
    return c;
  }

  void payload(Tag t, Value& v, int depth) {
    v.tag = t;
    if (depth > 512) { ok = false; return; }
    switch (t) {
      case TagByte: v.i = int8_t(be(1)); break;
      case TagShort: v.i = int16_t(be(2)); break;
      case TagInt: v.i = int32_t(be(4)); break;
      case TagLong: v.i = int64_t(be(8)); break;
      case TagFloat: { uint32_t b = uint32_t(be(4)); float f; std::memcpy(&f, &b, 4); v.d = f; break; }
      case TagDouble: { uint64_t b = be(8); double f; std::memcpy(&f, &b, 8); v.d = f; break; }
      case TagByteArray: {
        int32_t c = count();
        if (!need(size_t(c))) return;
        v.bytes.assign(reinterpret_cast<const int8_t*>(p + pos), reinterpret_cast<const int8_t*>(p + pos + c));
        pos += size_t(c);
        break;
      }
      case TagString: v.s = string(); break;
      case TagList: {
        v.listTag = Tag(be(1));
        int32_t c = count();
        if (v.listTag == TagEnd) break;
        if (size_t(c) > n) { ok = false; return; }
        v.list.resize(size_t(c));
        for (int32_t k = 0; k < c && ok; ++k) payload(v.listTag, v.list[size_t(k)], depth + 1);
        break;
      }
      case TagCompound:
        while (ok) {
          Tag ct = Tag(be(1));
          if (!ok || ct == TagEnd) break;
          if (ct > TagLongArray) { ok = false; break; }
          std::string name = string();
          v.compound.emplace_back(std::move(name), Value{});
          payload(ct, v.compound.back().second, depth + 1);
        }
        break;
      case TagIntArray: {
        int32_t c = count();
        if (!need(size_t(c) * 4)) return;
        v.ints.resize(size_t(c));
        for (auto& x : v.ints) x = int32_t(uint32_t(be(4)));
        break;
      }
      case TagLongArray: {
        int32_t c = count();
        if (!need(size_t(c) * 8)) return;
        v.longs.resize(size_t(c));
        for (auto& x : v.longs) x = int64_t(be(8));
        break;
      }
      default: ok = false;
    }
  }
};
}  // namespace

bool parse(const uint8_t* data, size_t size, Value& root, std::string& error) {
  Reader r{data, size};
  Tag t = Tag(r.be(1));
  if (!r.ok || t != TagCompound) {
    error = "NBT: la raíz no es un compound";
    return false;
  }
  r.string();
  root = Value{};
  r.payload(TagCompound, root, 0);
  if (!r.ok) {
    error = "NBT truncado o corrupto";
    return false;
  }
  return true;
}

bool decompress(const uint8_t* data, size_t size, std::vector<uint8_t>& out, std::string& error) {
  size_t outLen = 0;
  void* buf = nullptr;
  if (size >= 18 && data[0] == 0x1F && data[1] == 0x8B) {
    // gzip: cabecera (RFC 1952) + deflate sin envoltorio
    uint8_t flags = data[3];
    size_t pos = 10;
    if (flags & 4) {  // FEXTRA
      if (pos + 2 > size) { error = "gzip truncado"; return false; }
      pos += 2 + size_t(data[pos] | (data[pos + 1] << 8));
    }
    if (flags & 8) while (pos < size && data[pos++]) {}   // FNAME
    if (flags & 16) while (pos < size && data[pos++]) {}  // FCOMMENT
    if (flags & 2) pos += 2;                              // FHCRC
    if (pos >= size) { error = "gzip truncado"; return false; }
    buf = tinfl_decompress_mem_to_heap(data + pos, size - pos, &outLen, 0);
  } else if (size >= 2 && data[0] == 0x78) {
    buf = tinfl_decompress_mem_to_heap(data, size, &outLen, TINFL_FLAG_PARSE_ZLIB_HEADER);
  } else {
    out.assign(data, data + size);
    return true;
  }
  if (!buf) {
    error = "No se pudo descomprimir (gzip/zlib corrupto)";
    return false;
  }
  out.assign(static_cast<uint8_t*>(buf), static_cast<uint8_t*>(buf) + outLen);
  mz_free(buf);
  return true;
}

bool parseCompressed(const uint8_t* data, size_t size, Value& root, std::string& error) {
  std::vector<uint8_t> raw;
  return decompress(data, size, raw, error) && parse(raw.data(), raw.size(), root, error);
}

std::vector<uint8_t> gzip(const std::vector<uint8_t>& raw) {
  std::vector<uint8_t> out = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0xFF};
  size_t len = 0;
  void* comp = tdefl_compress_mem_to_heap(raw.data(), raw.size(), &len, 128 /* probes: rápido */);
  if (comp) {
    out.insert(out.end(), static_cast<uint8_t*>(comp), static_cast<uint8_t*>(comp) + len);
    mz_free(comp);
  }
  uint32_t crc = uint32_t(mz_crc32(MZ_CRC32_INIT, raw.data(), raw.size()));
  uint32_t isize = uint32_t(raw.size());
  for (int k = 0; k < 4; ++k) out.push_back(uint8_t(crc >> (8 * k)));
  for (int k = 0; k < 4; ++k) out.push_back(uint8_t(isize >> (8 * k)));
  return out;
}

// --------------------------------------------------------------------------------- escritura
void Writer::putByteArray(std::string_view name, const std::vector<uint8_t>& v) {
  tagHeader(TagByteArray, name);
  be(v.size(), 4);
  out.insert(out.end(), v.begin(), v.end());
}

void Writer::putIntArray(std::string_view name, const std::vector<int32_t>& v) {
  tagHeader(TagIntArray, name);
  be(v.size(), 4);
  for (int32_t x : v) be(uint64_t(uint32_t(x)), 4);
}

void Writer::putEmptyList(std::string_view name, Tag elementTag) {
  tagHeader(TagList, name);
  out.push_back(elementTag);
  be(0, 4);
}

void Writer::putValue(std::string_view name, const Value& v) {
  tagHeader(v.tag, name);
  payload(v);
}

void Writer::payload(const Value& v) {
  switch (v.tag) {
    case TagByte: out.push_back(uint8_t(v.i)); break;
    case TagShort: be(uint64_t(uint16_t(v.i)), 2); break;
    case TagInt: be(uint64_t(uint32_t(v.i)), 4); break;
    case TagLong: be(uint64_t(v.i), 8); break;
    case TagFloat: {
      float f = float(v.d);
      uint32_t b;
      std::memcpy(&b, &f, 4);
      be(b, 4);
      break;
    }
    case TagDouble: {
      uint64_t b;
      std::memcpy(&b, &v.d, 8);
      be(b, 8);
      break;
    }
    case TagByteArray:
      be(v.bytes.size(), 4);
      for (int8_t x : v.bytes) out.push_back(uint8_t(x));
      break;
    case TagString: rawString(v.s); break;
    case TagList:
      out.push_back(v.list.empty() ? v.listTag : v.list.front().tag);
      be(v.list.size(), 4);
      for (const Value& e : v.list) payload(e);
      break;
    case TagCompound:
      for (const auto& [k, c] : v.compound) putValue(k, c);
      out.push_back(TagEnd);
      break;
    case TagIntArray:
      be(v.ints.size(), 4);
      for (int32_t x : v.ints) be(uint64_t(uint32_t(x)), 4);
      break;
    case TagLongArray:
      be(v.longs.size(), 4);
      for (int64_t x : v.longs) be(uint64_t(x), 8);
      break;
    case TagEnd: break;
  }
}

}  // namespace mcrt::nbt
