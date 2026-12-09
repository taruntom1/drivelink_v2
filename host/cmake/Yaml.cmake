include(FetchContent)
FetchContent_Declare(rapidyaml
  URL https://github.com/biojppm/rapidyaml/releases/download/v0.16.0/rapidyaml.v0.16.0.singlehdr.hpp
  URL_HASH SHA256=0d0b8076174cf62f034406b03529fda542ebc9a17506d3bd6d949aedc4bfa6ab
  DOWNLOAD_NO_EXTRACT TRUE
  DOWNLOAD_NAME ryml.hpp
  DOWNLOAD_DIR ${FETCHCONTENT_BASE_DIR}/rapidyaml-src)
FetchContent_MakeAvailable(rapidyaml)
