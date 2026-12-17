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

// Desplazamiento robusto del origen (Wächter & Binder, Ray Tracing Gems cap. 6)
vec3 offsetRay(vec3 p, vec3 n) {
  const float origin = 1.0 / 32.0, floatScale = 1.0 / 65536.0, intScale = 256.0;
  ivec3 of = ivec3(intScale * n);
  vec3 pI = vec3(intBitsToFloat(floatBitsToInt(p.x) + ((p.x < 0.0) ? -of.x : of.x)),
                 intBitsToFloat(floatBitsToInt(p.y) + ((p.y < 0.0) ? -of.y : of.y)),
                 intBitsToFloat(floatBitsToInt(p.z) + ((p.z < 0.0) ? -of.z : of.z)));
  return vec3(abs(p.x) < origin ? p.x + floatScale * n.x : pI.x,
              abs(p.y) < origin ? p.y + floatScale * n.y : pI.y,
              abs(p.z) < origin ? p.z + floatScale * n.z : pI.z);
}

float luminance(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
float maxComp(vec3 c) { return max(c.x, max(c.y, c.z)); }

#endif
