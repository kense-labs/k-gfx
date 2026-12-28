file(READ "${INPUT}" code HEX)
string(REGEX REPLACE "(..)(..)(..)(..)" "0x\\4\\3\\2\\1u,\n" words "${code}")
file(WRITE "${OUTPUT}" "static const uint32_t ${NAME}_spv[] = {\n${words}};\n")
