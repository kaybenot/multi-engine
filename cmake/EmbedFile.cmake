# Writes a file as a C++ byte array, compiled into a library (a font that has to be there on every system).
# cmake -DINPUT=... -DOUTPUT=... -DNAME=kArray -P EmbedFile.cmake
file(READ ${INPUT} _hex HEX)
string(REGEX REPLACE "(................................)" "\\1\n" _hex "${_hex}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
file(WRITE ${OUTPUT} "constexpr unsigned char ${NAME}[] = {\n${_hex}};\n")
