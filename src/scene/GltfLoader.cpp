#include "scene/GltfLoader.h"

#include "scene/BlockMaterials.h"

#include <tiny_gltf.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>

namespace mcrt {

namespace {

glm::mat4 nodeMatrix(const tinygltf::Node& n) {
  if (n.matrix.size() == 16) {
    glm::mat4 m;
    for (int i = 0; i < 16; ++i) glm::value_ptr(m)[i] = float(n.matrix[i]);
    return m;
  }
  glm::mat4 m(1.0f);
  if (n.translation.size() == 3) m = glm::translate(m, glm::vec3(n.translation[0], n.translation[1], n.translation[2]));
  if (n.rotation.size() == 4)
    m *= glm::mat4_cast(glm::quat(float(n.rotation[3]), float(n.rotation[0]), float(n.rotation[1]), float(n.rotation[2])));
  if (n.scale.size() == 3) m = glm::scale(m, glm::vec3(n.scale[0], n.scale[1], n.scale[2]));
  return m;
}

// Lee un accessor como floats (vecN) o enteros (índices), respetando byteStride.
template <typename F>
void forEachElement(const tinygltf::Model& model, int accessorIdx, F&& fn) {
  const auto& acc = model.accessors[accessorIdx];
  const auto& view = model.bufferViews[acc.bufferView];
  const auto& buf = model.buffers[view.buffer];
  size_t compSize = tinygltf::GetComponentSizeInBytes(acc.componentType);
  size_t numComp = tinygltf::GetNumComponentsInType(acc.type);
  size_t stride = acc.ByteStride(view);
  if (stride == 0) stride = compSize * numComp;
  const uint8_t* base = buf.data.data() + view.byteOffset + acc.byteOffset;
  for (size_t i = 0; i < acc.count; ++i) fn(i, base + i * stride);
}

struct PendingTri {
  uint32_t a, b, c, material;
};

}  // namespace

bool loadGlbScene(const std::string& path, SceneData& out, std::string& error) {
  return loadGlbScenes({path}, out, error);
}

bool loadGlbScenes(const std::vector<std::string>& paths, SceneData& out, std::string& error) {
  out = SceneData{};
  out.sourcePath = paths.empty() ? std::string() : paths.front();
  out.boundsMin = glm::vec3(1e30f);
  out.boundsMax = glm::vec3(-1e30f);
  std::vector<PendingTri> opaqueTris, otherTris;
  std::map<uint64_t, uint32_t> textureByHash;  // atlas idénticos entre baldosas: una sola copia

  for (const std::string& path : paths) {
  tinygltf::TinyGLTF loader;
  tinygltf::Model model;
  std::string warn;
  bool ok = path.size() > 4 && (path.substr(path.size() - 4) == ".glb" || path.substr(path.size() - 4) == ".GLB")
                ? loader.LoadBinaryFromFile(&model, &error, &warn, path)
                : loader.LoadASCIIFromFile(&model, &error, &warn, path);
  if (!warn.empty()) std::fprintf(stderr, "[gltf] %s\n", warn.c_str());
  if (!ok) return false;

  // --- Texturas (imágenes del GLB -> RGBA8) ------------------------------------
  std::vector<uint32_t> texRemap;  // imagen del GLB -> índice global
  for (auto& img : model.images) {
    TextureData t;
    t.width = uint32_t(img.width);
    t.height = uint32_t(img.height);
    t.rgba.resize(size_t(t.width) * t.height * 4);
    int comp = img.component;
    for (size_t i = 0; i < size_t(t.width) * t.height; ++i)
      for (int c = 0; c < 4; ++c)
        t.rgba[i * 4 + c] = c < comp ? img.image[i * comp + c] : (c == 3 ? 255 : img.image[i * comp]);
    uint64_t h = 1469598103934665603ull ^ (uint64_t(t.width) << 32 | t.height);
    for (uint8_t b : t.rgba) h = (h ^ b) * 1099511628211ull;
    if (auto it = textureByHash.find(h); it != textureByHash.end()) {
      texRemap.push_back(it->second);
      continue;
    }
    if (out.textures.size() >= MAX_TEXTURES) {
      error = "La escena necesita más de " + std::to_string(MAX_TEXTURES) +
              " texturas (atlas de mcschemora); reduce el tamaño de la zona";
      return false;
    }
    textureByHash[h] = uint32_t(out.textures.size());
    texRemap.push_back(uint32_t(out.textures.size()));
    out.textures.push_back(std::move(t));
  }
  if (out.textures.empty()) {
    TextureData white;
    white.width = white.height = 1;
    white.rgba = {255, 255, 255, 255};
    out.textures.push_back(white);
  }

  // --- Recorrido de nodos ---------------------------------------------------------
  std::map<std::tuple<int, std::string, bool>, uint32_t> materialMap;  // (material gltf, bloque, tinte)

  auto getMaterial = [&](int gltfMat, const BlockInfo& block, bool hasTintIndex) -> uint32_t {
    bool useDefaultTint = false;
    if (gltfMat >= 0 && hasTintIndex) {
      auto& f = model.materials[gltfMat].pbrMetallicRoughness.baseColorFactor;
      useDefaultTint = f.size() == 4 && f[0] == 1.0 && f[1] == 1.0 && f[2] == 1.0;
    }
    // Clave: material + clase de bloque (emisión/agua) + si hay que aplicar tinte por defecto
    std::string classKey = std::to_string(block.emitMode) + ":" + std::to_string(block.emitStrength) + ":" +
                           (block.water ? "w" : "") + (useDefaultTint ? ":" + block.id : "");
    auto key = std::make_tuple(gltfMat, classKey, useDefaultTint);
    if (auto it = materialMap.find(key); it != materialMap.end()) return it->second;

    gpu::Material m{};
    m.baseColor = glm::vec4(1.0f);
    m.alphaCutoff = 0.5f;
    m.ior = 1.333f;
    m.type = MAT_OPAQUE;
    m.texture = 0;
    std::string name = "default";
    if (gltfMat >= 0) {
      const auto& gm = model.materials[gltfMat];
      name = gm.name;
      auto& f = gm.pbrMetallicRoughness.baseColorFactor;
      if (f.size() == 4) m.baseColor = glm::vec4(float(f[0]), float(f[1]), float(f[2]), float(f[3]));
      int texIdx = gm.pbrMetallicRoughness.baseColorTexture.index;
      if (texIdx >= 0 && model.textures[texIdx].source >= 0 && size_t(model.textures[texIdx].source) < texRemap.size())
        m.texture = texRemap[size_t(model.textures[texIdx].source)];
      if (gm.alphaMode == "MASK") {
        m.type = MAT_CUTOUT;
        m.alphaCutoff = float(gm.alphaCutoff);
      } else if (gm.alphaMode == "BLEND") {
        m.type = MAT_GLASS;
      }
    }
    if (useDefaultTint) m.baseColor = glm::vec4(block.defaultTint, m.baseColor.a);
    if (block.water) {
      m.type = MAT_WATER;
      if (m.baseColor.r == 1.0f && m.baseColor.g == 1.0f && m.baseColor.b == 1.0f)
        m.baseColor = glm::vec4(srgbHexToLinear(0x3F76E4), 1.0f);
    }
    m.emitMode = block.emitMode;
    m.emission = glm::vec3(block.emitStrength);
    uint32_t idx = uint32_t(out.materials.size());
    out.materials.push_back(m);
    out.materialNames.push_back(name + " / " + block.id + (block.emitMode ? " (emisivo)" : ""));
    materialMap[key] = idx;
    return idx;
  };

  std::function<void(int, const glm::mat4&, const std::string&)> visit = [&](int nodeIdx, const glm::mat4& parent,
                                                                             const std::string& parentName) {
    const auto& node = model.nodes[nodeIdx];
    glm::mat4 world = parent * nodeMatrix(node);
    std::string name = node.name.empty() ? parentName : node.name;
    if (node.mesh >= 0) {
      BlockInfo block = classifyBlock(name);
      ++out.blockCount;
      if (block.emitMode) ++out.emissiveBlockCount;
      glm::mat3 nrm = glm::transpose(glm::inverse(glm::mat3(world)));
      for (const auto& prim : model.meshes[node.mesh].primitives) {
        if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1) continue;
        auto itPos = prim.attributes.find("POSITION");
        if (itPos == prim.attributes.end()) continue;
        bool hasTint = false;
        if (prim.extras.IsObject() && prim.extras.Has("tint_index")) hasTint = prim.extras.Get("tint_index").IsInt();
        uint32_t mat = getMaterial(prim.material, block, hasTint);
        uint32_t base = uint32_t(out.vertices.size());
        size_t vcount = model.accessors[itPos->second].count;
        out.vertices.resize(base + vcount);
        forEachElement(model, itPos->second, [&](size_t i, const uint8_t* p) {
          float v[3];
          std::memcpy(v, p, sizeof(v));
          glm::vec3 wp = glm::vec3(world * glm::vec4(v[0], v[1], v[2], 1.0f));
          out.vertices[base + i].pos = wp;
          out.boundsMin = glm::min(out.boundsMin, wp);
          out.boundsMax = glm::max(out.boundsMax, wp);
        });
        if (auto it = prim.attributes.find("NORMAL"); it != prim.attributes.end())
          forEachElement(model, it->second, [&](size_t i, const uint8_t* p) {
            float v[3];
            std::memcpy(v, p, sizeof(v));
            out.vertices[base + i].normal = glm::normalize(nrm * glm::vec3(v[0], v[1], v[2]));
          });
        if (auto it = prim.attributes.find("TEXCOORD_0"); it != prim.attributes.end())
          forEachElement(model, it->second, [&](size_t i, const uint8_t* p) {
            float v[2];
            std::memcpy(v, p, sizeof(v));
            out.vertices[base + i].u = v[0];
            out.vertices[base + i].v = v[1];
          });
        std::vector<uint32_t> idx;
        if (prim.indices >= 0) {
          const auto& acc = model.accessors[prim.indices];
          idx.resize(acc.count);
          forEachElement(model, prim.indices, [&](size_t i, const uint8_t* p) {
            if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) { uint32_t x; std::memcpy(&x, p, 4); idx[i] = x; }
            else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) { uint16_t x; std::memcpy(&x, p, 2); idx[i] = x; }
            else idx[i] = *p;
          });
        } else {
          idx.resize(vcount);
          for (size_t i = 0; i < vcount; ++i) idx[i] = uint32_t(i);
        }
        bool opaque = out.materials[mat].type == MAT_OPAQUE;
        auto& dst = opaque ? opaqueTris : otherTris;
        for (size_t t = 0; t + 2 < idx.size(); t += 3)
          dst.push_back({base + idx[t], base + idx[t + 1], base + idx[t + 2], mat});
      }
    }
    for (int c : node.children) visit(c, world, name);
  };

  int sceneIdx = model.defaultScene >= 0 ? model.defaultScene : 0;
  if (!model.scenes.empty()) {
    for (int n : model.scenes[sceneIdx].nodes) visit(n, glm::mat4(1.0f), "");
  } else {
    for (int n = 0; n < int(model.nodes.size()); ++n) visit(n, glm::mat4(1.0f), "");
  }
  }  // for paths

  if (opaqueTris.empty() && otherTris.empty()) {
    error = "El GLB no contiene triángulos";
    return false;
  }

  // Centrar la escena en el origen (desplazamiento entero: los bloques siguen alineados a la
  // rejilla). Los mundos conservan sus coordenadas reales, que pueden ser de miles de bloques,
  // y la precisión de float32 es relativa a la magnitud de la posición.
  glm::vec3 shift = glm::floor((out.boundsMin + out.boundsMax) * 0.5f);
  shift.y = 0.0f;
  if (glm::any(glm::notEqual(shift, glm::vec3(0.0f)))) {
    for (auto& v : out.vertices) v.pos -= shift;
    out.boundsMin -= shift;
    out.boundsMax -= shift;
  }

  // Opacos primero: el BLAS usa dos geometrías (opaca sin any-hit, y alpha-test)
  out.opaqueTriCount = uint32_t(opaqueTris.size());
  for (auto* list : {&opaqueTris, &otherTris})
    for (auto& t : *list) {
      out.indices.insert(out.indices.end(), {t.a, t.b, t.c});
      out.triMaterial.push_back(t.material);
    }

  buildLightList(out);
  if (std::getenv("MCRT_VERBOSE")) {
    static const char* types[] = {"opaco", "alpha-test", "cristal", "agua"};
    for (size_t i = 0; i < out.materials.size(); ++i) {
      const auto& m = out.materials[i];
      std::printf("  [material %2zu] %-40s %-10s base=(%.2f %.2f %.2f %.2f) emit=%u x%.1f\n", i, out.materialNames[i].c_str(),
                  types[m.type], m.baseColor.r, m.baseColor.g, m.baseColor.b, m.baseColor.a, m.emitMode, m.emission.x);
    }
  }
  if (paths.size() > 1) std::printf("[escena] %zu GLB unidos (%zu atlas de texturas distintos)\n", paths.size(), out.textures.size());
  std::printf("[escena] %s: %zu bloques, %u triángulos (%u opacos), %zu materiales, %zu texturas, %zu tris emisivos\n",
              out.sourcePath.c_str(), out.blockCount, out.triangleCount(), out.opaqueTriCount, out.materials.size(),
              out.textures.size(), out.lights.size());
  return true;
}

void buildLightList(SceneData& s) {
  s.lights.clear();
  s.triLightPdf.assign(s.triangleCount(), 0.0f);
  std::vector<float> power;
  for (uint32_t t = 0; t < s.triangleCount(); ++t) {
    const auto& m = s.materials[s.triMaterial[t]];
    if (m.emitMode == EMIT_NONE) continue;
    const auto& a = s.vertices[s.indices[t * 3 + 0]];
    const auto& b = s.vertices[s.indices[t * 3 + 1]];
    const auto& c = s.vertices[s.indices[t * 3 + 2]];
    float area = 0.5f * glm::length(glm::cross(b.pos - a.pos, c.pos - a.pos));
    if (area <= 1e-8f) continue;
    // Emisión media: muestreo 6x6 de la textura sobre el triángulo (igual que en el shader)
    const auto& tex = s.textures[std::min<uint32_t>(m.texture, uint32_t(s.textures.size() - 1))];
    glm::vec3 sum(0.0f);
    int n = 0;
    for (int i = 0; i < 6; ++i)
      for (int j = 0; j < 6 - i; ++j) {
        float u = (i + 0.33f) / 6.0f, v = (j + 0.33f) / 6.0f;
        if (u + v > 1.0f) continue;
        float w = 1.0f - u - v;
        float tu = a.u * w + b.u * u + c.u * v, tv = a.v * w + b.v * u + c.v * v;
        uint32_t px = std::min(tex.width - 1, uint32_t(std::max(0.0f, tu - std::floor(tu)) * tex.width));
        uint32_t py = std::min(tex.height - 1, uint32_t(std::max(0.0f, tv - std::floor(tv)) * tex.height));
        const uint8_t* p = &tex.rgba[(size_t(py) * tex.width + px) * 4];
        auto lin = [](uint8_t x) { float c = x / 255.0f; return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
        glm::vec3 col = glm::vec3(lin(p[0]), lin(p[1]), lin(p[2])) * glm::vec3(m.baseColor);
        if (m.emitMode == EMIT_MASKED) {
          float mx = std::max(col.r, std::max(col.g, col.b));
          float k = glm::clamp((mx - 0.45f) / (0.8f - 0.45f), 0.0f, 1.0f);
          col *= k * k * (3.0f - 2.0f * k);
        }
        sum += col * m.emission;
        ++n;
      }
    glm::vec3 avg = n ? sum / float(n) : glm::vec3(0.0f);
    float pw = (0.2126f * avg.r + 0.7152f * avg.g + 0.0722f * avg.b) * area;
    if (pw <= 1e-6f) continue;
    gpu::LightTri lt{};
    lt.tri = t;
    lt.area = area;
    s.lights.push_back(lt);
    power.push_back(pw);
  }
  double total = 0.0;
  for (float p : power) total += p;
  double acc = 0.0;
  for (size_t i = 0; i < s.lights.size(); ++i) {
    acc += power[i];
    s.lights[i].cdf = float(acc / total);
    s.lights[i].pdfSelect = float(power[i] / total);
    s.triLightPdf[s.lights[i].tri] = s.lights[i].pdfSelect;
  }
  if (!s.lights.empty()) s.lights.back().cdf = 1.0f;
}

}  // namespace mcrt
