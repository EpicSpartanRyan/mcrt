// Utilidades de muestreo para el path tracer.
#ifndef MCRT_COMMON_GLSL
#define MCRT_COMMON_GLSL

const float PI     = 3.14159265358979323846;
const float INV_PI = 0.31830988618379067154;

// --- RNG: PCG hash -----------------------------------------------------------
uint pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
uint initRNG(uvec2 pix, uint frame) {
  uint s = pix.x * 1973u + pix.y * 9277u + frame * 26699u;
  pcg(s);
  return s ^ 0x9E3779B9u;
}
float rnd(inout uint state) { return float(pcg(state) >> 8) * (1.0 / 16777216.0); }
vec2  rnd2(inout uint state) { return vec2(rnd(state), rnd(state)); }

// --- Bases y muestreo ----------------------------------------------------------
void orthoBasis(vec3 n, out vec3 t, out vec3 b) {
  float s = n.z >= 0.0 ? 1.0 : -1.0;
  float a = -1.0 / (s + n.z);
  float c = n.x * n.y * a;
  t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
  b = vec3(c, s + n.y * n.y * a, -n.y);
}
vec3 cosineSampleHemisphere(vec3 n, vec2 u) {
  float r = sqrt(u.x), phi = 2.0 * PI * u.y;
  vec3 t, b; orthoBasis(n, t, b);
  return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u.x)));
}
vec3 sampleCone(vec3 dir, float cosMax, vec2 u) {
  float cosT = mix(1.0, cosMax, u.x);
  float sinT = sqrt(max(0.0, 1.0 - cosT * cosT));
  float phi = 2.0 * PI * u.y;
  vec3 t, b; orthoBasis(dir, t, b);
  return normalize(t * (cos(phi) * sinT) + b * (sin(phi) * sinT) + dir * cosT);
}
vec3 sampleSphere(vec2 u) {
  float z = 1.0 - 2.0 * u.x, r = sqrt(max(0.0, 1.0 - z * z)), phi = 2.0 * PI * u.y;
  return vec3(r * cos(phi), r * sin(phi), z);
}
vec2 sampleDisk(vec2 u) {
  float r = sqrt(u.x), phi = 2.0 * PI * u.y;
  return r * vec2(cos(phi), sin(phi));
}
float powerHeuristic(float a, float b) {
  float a2 = a * a, b2 = b * b;
  return a2 / max(a2 + b2, 1e-20);
}

// --- Fresnel -------------------------------------------------------------------
float fresnelDielectric(float cosI, float eta /* n_i / n_t */) {
  float sin2T = eta * eta * max(0.0, 1.0 - cosI * cosI);
  if (sin2T >= 1.0) return 1.0;
  float cosT = sqrt(1.0 - sin2T);
  float rs = (eta * cosI - cosT) / (eta * cosI + cosT);
  float rp = (cosI - eta * cosT) / (cosI + eta * cosT);
  return 0.5 * (rs * rs + rp * rp);
}

float luminance(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
float maxComp(vec3 c) { return max(c.x, max(c.y, c.z)); }

// Origen de un rayo secundario: se desplaza a lo largo de la normal para no volver a chocar
// con la superficie de partida. La precisión de float32 es relativa (~1.2e-7 * |p|), así que
// el margen es ~32 ulp de la coordenada mayor más un mínimo absoluto. La escena se centra en
// el origen al cargarla (GltfLoader), por lo que |p| se mantiene pequeño.
vec3 offsetRay(vec3 p, vec3 n) {
  float scale = max(maxComp(abs(p)), 1.0);
  return p + n * (scale * 4.0e-6 + 1.0e-4);
}

#endif
