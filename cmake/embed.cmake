# Turns a file into a C array, and its size into a number called NAME_size:
# cmake -DINPUT=... -DOUTPUT=... -DNAME=... -P embed.cmake
file(READ "${INPUT}" hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REGEX REPLACE "(................................................................................)" "\\1\n" bytes "${bytes}")
file(WRITE "${OUTPUT}" "extern const unsigned char ${NAME}[];\nextern const unsigned ${NAME}_size;\nconst unsigned char ${NAME}[] = {\n${bytes}\n};\nconst unsigned ${NAME}_size = sizeof ${NAME};\n")
