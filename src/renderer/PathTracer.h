#pragma once
// Path tracer por compute + ray query, post-proceso y objetivos de render (viewport / exportación).
#include "renderer/AccelStructure.h"
#include "renderer/Resources.h"
#include "scene/Environment.h"
#include "scene/SceneData.h"

#include <atomic>
#include <future>
#include <string>
#include <vector>

namespace mcrt {

enum class PostSource : int { Accumulated = 0, Dlss = 1, Optix = 2 };

// Memoria de ReSTIR DI de un RenderTarget (reservorios y superficie primaria: 32 B/píxel cada buffer).
enum class RestirMemory : int {
  Full = 0,     // 6 buffers: reuso temporal + espacial (viewport)
  Reduced = 1,  // 3 buffers: sin reuso temporal (exportación: la acumulación ya promedia muchas muestras)
  Off = 2,      // sin buffers: ReSTIR desactivado en este target
};
uint32_t restirBufferCount(RestirMemory m);

// Conjunto de imágenes de un "lienzo" de render. El viewport tiene uno y cada exportación PNG otro.
struct RenderTarget {
  VkExtent2D renderSize{};   // resolución interna del path tracer
  VkExtent2D outputSize{};   // resolución de salida (ventana o PNG)
  Image accum, color, albedo, normal, depth, motion, specAlbedo;  // tamaño de render
  Image dlssOut;     // tamaño de salida (DLSS-RR)
  Image optixOut;    // tamaño de render (OptiX denoiser)
  Image ldr;         // RGBA8 final, tamaño de salida
  // Bloom dual-Kawase: niveles de bajada (1/2 ... 1/128 de la salida) y de subida (el 0 lo lee el post)
  Image bloomDown[BLOOM_LEVELS], bloomUp[BLOOM_LEVELS - 1];
  Buffer uniforms;   // FrameUniforms (host visible)
  // ReSTIR DI: reservorios (inicial, temporal, final x2) y superficie primaria (x2), ping-pong por frame.
  // Reduced solo reserva resInit, resFinal[0] y gsurf[0] (recordTrace reparte los papeles); Off, ninguno.
  RestirMemory restirMemory = RestirMemory::Full;
  Buffer resInit, resTemporal, resFinal[2], gsurf[2];
  uint32_t  restirParity = 0;
  bool      restirHistory = false;
  glm::vec3 prevCamPos{0.0f};
  bool      hasPrevCam = false;
  VkDescriptorSet traceSet = VK_NULL_HANDLE;
  VkDescriptorSet postSets[3] = {};
  // Bloom: prefiltro por fuente (acumulada / DLSS / OptiX), bajadas y subidas
  VkDescriptorSet bloomPrefilterSets[3] = {};
  VkDescriptorSet bloomDownSets[BLOOM_LEVELS - 1] = {};
  VkDescriptorSet bloomUpSets[BLOOM_LEVELS - 1] = {};
  VkDescriptorSet packSet = VK_NULL_HANDLE;
  uint64_t sceneVersion = 0;
  uint32_t accumulated = 0;  // muestras acumuladas por píxel
  uint32_t frameIndex = 0;
  bool     valid() const { return accum.image != VK_NULL_HANDLE; }
};

class PathTracer {
public:
  bool init(VulkanContext& ctx, const std::string& shaderDir, std::string& error);
  void destroy();

  // Sube geometría/texturas y construye BLAS/TLAS. false (sin escena) si no cabe en la VRAM.
  // reserveBytes: VRAM que tiene que quedar libre después (la imagen de render más pequeña que se
  // aceptaría crear): si no, la escena se rechaza con el error antes de reservar nada.
  bool setScene(const SceneData& scene, std::string& error, uint64_t reserveBytes = 0);
  // VRAM que ocuparía 'scene' en la GPU (estimación calibrada; ver SceneAccel::estimateBytes)
  static uint64_t estimateSceneBytes(const SceneData& scene);
  void clearScene();
  // HDRI de iluminación (nullptr = ninguno: textura negra 1x1). Reinicia la acumulación.
  void setEnvironment(const EnvironmentData* env);
  bool hasEnvironment() const { return envLoaded_; }
  glm::vec2 environmentDistSize() const { return envDist_; }
  bool hasScene() const { return sceneLoaded_; }
  // Caché de radiancia SHaRC: compilada (MCRT_WITH_SHARC) y soportada por la GPU
  bool sharcAvailable() const { return sharcPipe_ != VK_NULL_HANDLE; }
  const std::string& sharcStatus() const { return sharcStatus_; }
  // Mundo esférico: sus pipelines (specialization constant) se compilan en segundo plano la primera
  // vez que se piden (en frío el driver tarda minutos; luego queda en su caché). Mientras, la vista
  // sale plana y curveStatus() lo dice. Llamar una vez por frame antes de recordTrace: devuelve true
  // el frame en que pasan a usarse (hay que reiniciar la acumulación).
  bool        pollCurvePipelines(bool wanted);
  void        waitCurvePipelines();   // headless: compila (si hace falta) y espera
  std::string curveStatus() const;
  void resetSharc() { sharcNeedsClear_ = true; }
  const SceneData& sceneInfo() const { return sceneCopyLite_; }

  // Dentro de un VkThrowScope lanza VkError si no cabe; lo ya reservado se libera antes de lanzar.
  void createTarget(RenderTarget& t, VkExtent2D renderSize, VkExtent2D outputSize,
                    RestirMemory restir = RestirMemory::Full);
  void destroyTarget(RenderTarget& t);
  // VRAM que reserva createTarget (bytes sin alineación del driver)
  static uint64_t estimateTargetBytes(VkExtent2D renderSize, VkExtent2D outputSize, RestirMemory restir);
  bool hasEmissiveLights() const { return lightCount_ > 0; }

  // Graba el pase de path tracing. 'fu' ya trae cámara/sol; se completan los campos de escena.
  void recordTrace(VkCommandBuffer cmd, RenderTarget& t, gpu::FrameUniforms fu);
  // Bloom (si pp.bloomIntensity > 0) y post. 'bloom' trae umbral, suavidad y radio; el resto lo rellena.
  void recordPost(VkCommandBuffer cmd, RenderTarget& t, const gpu::PostParams& pp, PostSource src,
                  const gpu::BloomParams& bloom = {});
  // Empaqueta color/albedo/normal en buffers lineales para OptiX.
  void recordOptixPack(VkCommandBuffer cmd, RenderTarget& t, const glm::mat4& view, const Buffer& color,
                       const Buffer& albedo, const Buffer& normal);
  void recordCopyOptixOutput(VkCommandBuffer cmd, RenderTarget& t, const Buffer& output);
  // Copia un texel de profundidad (para enfoque con click) a un buffer legible desde CPU.
  void recordPick(VkCommandBuffer cmd, RenderTarget& t, uint32_t x, uint32_t y);
  float pickResult() const;

  // Timestamps GPU del pase de trazado
  void  recordTimestamp(VkCommandBuffer cmd, uint32_t index);
  float lastTraceMs();

private:
  void writeTraceDescriptors(RenderTarget& t);
  void recordBloom(VkCommandBuffer cmd, RenderTarget& t, const gpu::PostParams& pp, PostSource src,
                   gpu::BloomParams bp);
  VkPipeline createComputePipeline(const std::string& spv, VkPipelineLayout layout, bool curvedWorld = false);
  void       buildCurvePipelines();   // hilo de fondo

  VulkanContext* ctx_ = nullptr;
  VkDescriptorSetLayout traceLayout_ = VK_NULL_HANDLE, postLayout_ = VK_NULL_HANDLE, packLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout tracePipeLayout_ = VK_NULL_HANDLE, postPipeLayout_ = VK_NULL_HANDLE, packPipeLayout_ = VK_NULL_HANDLE;
  VkPipeline tracePipe_ = VK_NULL_HANDLE, postPipe_ = VK_NULL_HANDLE, packPipe_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout bloomLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout bloomPipeLayout_ = VK_NULL_HANDLE;
  VkPipeline bloomPipe_ = VK_NULL_HANDLE;
  VkPipeline restirPipes_[3] = {};   // inicial, temporal, espacial
  VkPipeline sharcPipe_ = VK_NULL_HANDLE, sharcUpdatePipe_ = VK_NULL_HANDLE, sharcResolvePipe_ = VK_NULL_HANDLE;
  Buffer sharcHash_, sharcAccum_, sharcResolved_;
  uint32_t sharcCapacity_ = 0;
  bool sharcNeedsClear_ = true;
  std::string sharcStatus_ = "no compilada";
  // Variantes con el mundo esférico (constant_id 0 = true). Sin él, los pipelines normales no llevan
  // ese código (el driver lo elimina), así que apagado no cuesta nada.
  std::string       shaderDir_;
  std::atomic<int>  curveState_{0};   // 0 sin pedir, 1 compilando, 2 listos, 3 fallo
  std::future<void> curveJob_;
  bool              curveUsable_ = false;  // solo el hilo principal: recordTrace los usa
  VkPipeline        traceCurvePipe_ = VK_NULL_HANDLE, sharcCurvePipe_ = VK_NULL_HANDLE, sharcUpdateCurvePipe_ = VK_NULL_HANDLE;
  VkPipeline        restirCurvePipes_[2] = {};  // inicial y temporal (el espacial no usa la curva)
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  VkSampler nearestSampler_ = VK_NULL_HANDLE, linearSampler_ = VK_NULL_HANDLE;
  VkQueryPool queryPool_ = VK_NULL_HANDLE;
  float timestampPeriod_ = 1.0f;
  Buffer pickBuffer_;

  // Escena en GPU
  bool sceneLoaded_ = false;
  uint64_t sceneVersion_ = 1;
  SceneData sceneCopyLite_;  // solo metadatos (sin geometría) para la UI
  Buffer vertices_, indices_, triMaterial_, materials_, lights_, tileRects_;
  std::vector<Image> textures_;
  SceneAccel accel_;
  uint32_t lightCount_ = 0;
  float    posScale_ = 1.0f;  // tamaño (bloques) de la unidad de PackedVertex

  // HDRI
  Image envImage_;
  Buffer envMarginal_, envConditional_, envPdf_;
  bool envLoaded_ = false;
  glm::vec2 envDist_{1.0f, 1.0f};
  VkSampler envSampler_ = VK_NULL_HANDLE;
  void destroyEnvironment();
};

}  // namespace mcrt
