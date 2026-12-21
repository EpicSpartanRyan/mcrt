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
  Image ldr;         // RGBA16F final tonemapeado, tamaño de salida (8 bits + dither al exportar)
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
  // Frame en curso (recordTraceBegin -> finishTrace): pipeline elegido y lo que suma al terminar
  VkPipeline slicePipe = VK_NULL_HANDLE;
  uint32_t   sliceSpp = 1;
  bool       sliceAccumulate = false, sliceRestir = false;
  uint32_t accumulated = 0;  // muestras acumuladas por píxel
  // Pases de render (exportación con PSD): 10 vec4 por píxel (rgb sumado, a = muestras); vacío = sin pases
  Buffer passes;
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
  // Pases de render: reserva (o libera) su buffer en 't'; desde el siguiente frame el trazado los separa.
  static uint64_t passBytes(VkExtent2D renderSize);
  bool enablePasses(RenderTarget& t, bool on, std::string& error);
  // Media por píxel de cada pase: rgb[(pase * h + y) * w + x] * 3, tamaño de render
  bool readPasses(RenderTarget& t, std::vector<float>& rgb, std::string& error);
  // Mundo esférico: sus pipelines (specialization constant) se compilan en segundo plano la primera
  // vez que se piden (en frío el driver tarda minutos; luego queda en su caché). Mientras, la vista
  // sale plana y curveStatus() lo dice. Llamar una vez por frame antes de recordTrace: devuelve true
  // el frame en que pasan a usarse (hay que reiniciar la acumulación).
  bool        pollCurvePipelines(bool wanted);
  void        waitCurvePipelines();   // headless: compila (si hace falta) y espera
  // Pipelines de pases (exportación con PSD): la primera compilación tarda minutos (la caché del driver la
  // deja en ~1 s después), así que la app la lanza en segundo plano al arrancar
  void        preparePassPipelines();
  std::string curveStatus() const;
  bool        curvePipelinesReady() const { return curveUsable_; }  // la vista ya sale curvada (si se pide)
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
  // El mismo pase repartido en varios envíos (la UI no espera al frame entero): begin (uniforms y
  // pases previos: SHaRC, ReSTIR), franjas de filas [row0, row0 + rows) y finishTrace cuando se
  // grabó la última. Hasta finishTrace los uniforms del target no se pueden reescribir.
  void recordTraceBegin(VkCommandBuffer cmd, RenderTarget& t, gpu::FrameUniforms fu);
  // barrierAfter = false entre franjas del mismo frame: las filas son independientes y así la
  // siguiente franja se solapa con la cola de hilos lentos de la anterior (sin vaciar la GPU)
  void recordTraceRows(VkCommandBuffer cmd, RenderTarget& t, uint32_t row0, uint32_t rows, bool barrierAfter = true);
  void finishTrace(RenderTarget& t);
  // El frame empezado con recordTraceBegin sigue siendo válido (la escena no cambió desde entonces)
  bool traceInProgressValid(const RenderTarget& t) const { return t.slicePipe != VK_NULL_HANDLE && t.sceneVersion == sceneVersion_; }
  // Bloom (si pp.bloomIntensity > 0) y post. 'bloom' trae umbral, suavidad y radio; el resto lo rellena.
  void recordPost(VkCommandBuffer cmd, RenderTarget& t, const gpu::PostParams& pp, PostSource src,
                  const gpu::BloomParams& bloom = {});
  // Empaqueta color/albedo/normal en buffers lineales para OptiX.
  void recordOptixPack(VkCommandBuffer cmd, RenderTarget& t, const glm::mat4& view, const Buffer& color,
                       const Buffer& albedo, const Buffer& normal);
  void recordCopyOptixOutput(VkCommandBuffer cmd, RenderTarget& t, const Buffer& output);
  // Sonda de distancias (probe.comp): un rayo de cámara estenopeico por punto (píxeles del render de
  // 't'), con la cámara y los ajustes del último frame grabado en 't'. Síncrona: espera a la GPU.
  struct ProbeHit {
    int       type = 0;       // 0 cielo, 1 geometría, 2 nube, 3 océano, 4 más allá del clip end
    float     depth = 0.0f;   // en el eje de la cámara (bloques)
    glm::vec3 pos{0.0f};      // mundo plano
    int       material = -1, texture = -1;
    uint32_t  triangle = 0;
    glm::vec2 uv{0.0f};
  };
  bool probe(RenderTarget& t, const std::vector<glm::vec2>& pixels, std::vector<ProbeHit>& out, std::string& error);

  // Timestamps GPU: 4 pares (0,1)..(6,7); un índice par reinicia su par. lastTraceMs(par) en ms, o -1
  // si ese par no se escribió desde que se reinició
  void  recordTimestamp(VkCommandBuffer cmd, uint32_t index);
  float lastTraceMs(uint32_t pair = 0);

private:
  void writeTraceDescriptors(RenderTarget& t);
  void recordBloom(VkCommandBuffer cmd, RenderTarget& t, const gpu::PostParams& pp, PostSource src,
                   gpu::BloomParams bp);
  VkPipeline createComputePipeline(const std::string& spv, VkPipelineLayout layout, bool curvedWorld = false,
                                   bool renderPasses = false);
  // Variantes del trazado con los pases (constant_id 1): [mundo esférico * 2 + SHaRC], bajo demanda
  VkPipeline passPipes_[4] = {};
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
  std::future<void> passJob_;
  bool              curveUsable_ = false;  // solo el hilo principal: recordTrace los usa
  VkPipeline        traceCurvePipe_ = VK_NULL_HANDLE, sharcCurvePipe_ = VK_NULL_HANDLE, sharcUpdateCurvePipe_ = VK_NULL_HANDLE;
  VkPipeline        restirCurvePipes_[2] = {};  // inicial y temporal (el espacial no usa la curva)
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  VkSampler nearestSampler_ = VK_NULL_HANDLE, linearSampler_ = VK_NULL_HANDLE;
  VkQueryPool queryPool_ = VK_NULL_HANDLE;
  float timestampPeriod_ = 1.0f;
  Buffer probeBuffer_;  // sonda: entrada y salida (host visible)
  VkPipeline probePipe_ = VK_NULL_HANDLE, probeCurvePipe_ = VK_NULL_HANDLE;  // se crean al primer uso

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
