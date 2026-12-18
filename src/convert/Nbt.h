#pragma once
// NBT (Named Binary Tag) de Minecraft: lectura a un árbol, descompresión gzip/zlib y un
// escritor mínimo en streaming (suficiente para generar archivos .schem).
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mcrt::nbt {

enum Tag : uint8_t {
  TagEnd = 0, TagByte, TagShort, TagInt, TagLong, TagFloat, TagDouble,
  TagByteArray, TagString, TagList, TagCompound, TagIntArray, TagLongArray
};

struct Value {
  Tag                                        tag = TagEnd;
  int64_t                                    i = 0;      // Byte/Short/Int/Long
  double                                     d = 0.0;    // Float/Double
  std::string                                s;          // String
  std::vector<int8_t>                        bytes;      // ByteArray
  std::vector<int32_t>                       ints;       // IntArray
  std::vector<int64_t>                       longs;      // LongArray
  Tag                                        listTag = TagEnd;
  std::vector<Value>                         list;       // List
  std::vector<std::pair<std::string, Value>> compound;   // Compound

  const Value* get(std::string_view key) const;          // nullptr si no existe / no es compound
  int64_t      num(std::string_view key, int64_t def = 0) const;
  std::string  str(std::string_view key, const std::string& def = {}) const;
};

// Árbol a partir de NBT sin comprimir (compound raíz con nombre).
bool parse(const uint8_t* data, size_t size, Value& root, std::string& error);
// Detecta gzip (1F 8B), zlib (78 xx) o datos sin comprimir y descomprime.
bool decompress(const uint8_t* data, size_t size, std::vector<uint8_t>& out, std::string& error);
// Descomprime + parsea.
bool parseCompressed(const uint8_t* data, size_t size, Value& root, std::string& error);
// gzip de un buffer (para escribir .schem).
std::vector<uint8_t> gzip(const std::vector<uint8_t>& raw);

// Escritor en streaming: el usuario abre/cierra compounds y listas en el orden correcto.
class Writer {
public:
  std::vector<uint8_t> out;

  void beginRoot(std::string_view name) { tagHeader(TagCompound, name); }
  void endRoot() { out.push_back(TagEnd); }
  void beginCompound(std::string_view name) { tagHeader(TagCompound, name); }
  void endCompound() { out.push_back(TagEnd); }
  void putByte(std::string_view name, int8_t v) { tagHeader(TagByte, name); out.push_back(uint8_t(v)); }
  void putShort(std::string_view name, int16_t v) { tagHeader(TagShort, name); be(uint64_t(uint16_t(v)), 2); }
  void putInt(std::string_view name, int32_t v) { tagHeader(TagInt, name); be(uint64_t(uint32_t(v)), 4); }
  void putString(std::string_view name, std::string_view v) { tagHeader(TagString, name); rawString(v); }
  void putByteArray(std::string_view name, const std::vector<uint8_t>& v);
  void putIntArray(std::string_view name, const std::vector<int32_t>& v);
  void putEmptyList(std::string_view name, Tag elementTag);
  // Cualquier valor del árbol de parse() (p. ej. para reescribir un .schem modificado).
  void putValue(std::string_view name, const Value& v);

private:
  void payload(const Value& v);
  void tagHeader(Tag t, std::string_view name) { out.push_back(t); rawString(name); }
  void rawString(std::string_view s) { be(s.size(), 2); out.insert(out.end(), s.begin(), s.end()); }
  void be(uint64_t v, int bytes) {
    for (int k = bytes - 1; k >= 0; --k) out.push_back(uint8_t(v >> (8 * k)));
  }
};

}  // namespace mcrt::nbt
