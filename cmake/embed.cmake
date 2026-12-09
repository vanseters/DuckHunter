# Generates a C++ source embedding binary files as byte arrays.
# Usage: cmake -DOUT=file.cpp -DINPUTS="a.ttf,b.ttf" -P embed.cmake
file(WRITE ${OUT} "// generated - do not edit\nnamespace fonts {\n")
string(REPLACE "," ";" INPUT_LIST "${INPUTS}")
foreach(SRCFILE IN LISTS INPUT_LIST)
  get_filename_component(NAME ${SRCFILE} NAME_WE)
  string(REPLACE "-" "_" NAME ${NAME})
  file(READ ${SRCFILE} HEX HEX)
  string(LENGTH "${HEX}" HEXLEN)
  math(EXPR LEN "${HEXLEN} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX}")
  file(APPEND ${OUT} "extern const unsigned char font_${NAME}[] = {${BYTES}};\nextern const unsigned int font_${NAME}_len = ${LEN};\n")
endforeach()
file(APPEND ${OUT} "}\n")
