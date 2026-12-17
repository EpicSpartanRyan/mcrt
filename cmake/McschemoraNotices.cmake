# Reproduce el conjunto de avisos de licencia que mcschemora incluye en su distribución
# (igual que bindings/python/build.rs de mcschemora v0.3.1): mcschemora.exe embebe esos datos,
# así que los paquetes de mcrt deben llevar los mismos avisos.
#   mcrt_generate_mcschemora_notices(<código fuente de mcschemora> <carpeta de salida>)

# Devuelve el miembro 'key' de un objeto JSON como texto JSON válido (string(JSON GET) quita
# las comillas a los valores de tipo cadena).
function(_mcrt_json_member out json key)
  string(JSON type TYPE "${json}" ${key})
  string(JSON value GET "${json}" ${key})
  if(type STREQUAL "STRING")
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    set(value "\"${value}\"")
  endif()
  set(${out} "${value}" PARENT_SCOPE)
endfunction()

function(mcrt_generate_mcschemora_notices src out)
  set(map
    "LICENSE|LICENSE"
    "bindings/python/NOTICE|NOTICE"
    "data/block-models/SOURCE.md|block-models/SOURCE.md"
    "data/block-models/LICENSE|block-models/LICENSE"
    "data/wiki-sprites/SOURCE.md|wiki-sprites/SOURCE.md"
    "data/entity-models/SOURCE.md|entity-models/SOURCE.md"
    "src/catalog/storage/native/SOURCE.md|runtime-data/SOURCE.md"
    "src/catalog/data/SOURCE.md|catalogs/SOURCE.md"
    "src/catalog/recipes/SOURCE.md|recipes/SOURCE.md"
    "data/cost/java/values/SOURCE.md|material-values/SOURCE.md")
  foreach(entry IN LISTS map)
    string(REPLACE "|" ";" pair "${entry}")
    list(GET pair 0 from)
    list(GET pair 1 to)
    if(NOT EXISTS "${src}/${from}")
      message(FATAL_ERROR "Falta ${from} en mcschemora: revisa el mapeo de avisos si cambiaste de versión")
    endif()
    configure_file("${src}/${from}" "${out}/${to}" COPYONLY)
  endforeach()

  file(READ "${src}/data/entity-models/entities.json" entities)
  _mcrt_json_member(source "${entities}" source)
  file(WRITE "${out}/entity-models/ATTRIBUTION.json" "{\"source\":${source}}")

  file(READ "${src}/data/wiki-sprites/sprites.json" sprites)
  _mcrt_json_member(source "${sprites}" source)
  _mcrt_json_member(files "${sprites}" files)
  file(WRITE "${out}/wiki-sprites/ATTRIBUTION.json" "{\"files\":${files},\"source\":${source}}")
endfunction()
