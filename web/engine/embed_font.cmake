# Generates a C++ byte array from a binary file (LiberationSans-Regular.ttf).
file(READ "${IN_FILE}" HEX_DATA HEX)
string(LENGTH "${HEX_DATA}" HEX_LEN)
math(EXPR BYTE_LEN "${HEX_LEN} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," C_BYTES "${HEX_DATA}")
file(WRITE "${OUT_FILE}"
"// Generated from ${IN_FILE}\n"
"extern \"C\" {\n"
"extern const unsigned char kLiberationSansTtf[] = {${C_BYTES}};\n"
"extern const unsigned int kLiberationSansTtfSize = ${BYTE_LEN}u;\n"
"}\n"
)
