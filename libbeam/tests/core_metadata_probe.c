/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * Prints the file-local names libbeam's BEAM reader decodes from each .beam,
 * in the format of tests/fixtures/metadata_reference.escript, which prints
 * OTP's beam_lib view of the same file:
 *
 *   FILE PATH
 *   ATOM INDEX HEX
 *   IMPORT_NAME MODULE_HEX FUNCTION_HEX ARITY
 *   EXPORT_NAME FUNCTION_HEX ARITY
 *
 * It also checks that the decoded Code header and code bytes are the ones in
 * the file, and that the reader frees everything it allocated. Atom names are
 * hex so that every byte compares exactly.
 */
#include "beam_image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *current = "";

static void fail(const char *what) {
    fprintf(stderr, "core_metadata_probe: %s: %s\n", current, what);
    exit(1);
}

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) fail("cannot open the BEAM file");
    unsigned char *bytes = NULL;
    size_t length = 0, capacity = 0;
    for (;;) {
        if (length == capacity) {
            capacity = capacity ? capacity * 2 : 65536;
            unsigned char *grown = realloc(bytes, capacity);
            if (!grown) fail("out of memory");
            bytes = grown;
        }
        const size_t got = fread(bytes + length, 1, capacity - length, file);
        length += got;
        if (got == 0) break;
    }
    if (ferror(file)) fail("cannot read the BEAM file");
    fclose(file);
    *size = length;
    return bytes;
}

static uint32_t word(const unsigned char *bytes, size_t size, size_t offset) {
    if (offset > size || size - offset < 4) fail("truncated BEAM word");
    return (uint32_t)bytes[offset] << 24 | (uint32_t)bytes[offset + 1] << 16 |
           (uint32_t)bytes[offset + 2] << 8 | (uint32_t)bytes[offset + 3];
}

static void hex(BeamBeamBytes value) {
    for (size_t i = 0; i < value.size; ++i) printf("%02X", value.data[i]);
}

static BeamBeamBytes atom(const BeamBeamImage *image, uint32_t index) {
    BeamBeamBytes value;
    if (beam_beam_image_atom(image, index, &value) != BEAM_BEAM_OK) fail("invalid file-local atom index");
    return value;
}

/* The Code chunk's header fields and code bytes, as the file holds them. */
static void check_code(const unsigned char *bytes, size_t size, const BeamBeamImageInfo *info) {
    int found = 0;
    for (size_t offset = 12; offset < size;) {
        if (size - offset < 8) fail("truncated chunk header");
        const size_t length = word(bytes, size, offset + 4);
        if (length > size - offset - 8) fail("chunk overruns the file");
        if (memcmp(bytes + offset, "Code", 4) == 0) {
            if (found) fail("two Code chunks");
            found = 1;
            if (length < 20) fail("short Code chunk");
            const size_t header = word(bytes, size, offset + 8);
            if (header < 16 || header > length - 4) fail("bad Code header size");
            if (word(bytes, size, offset + 12) != 0) fail("unexpected instruction set");
            if (info->max_opcode != word(bytes, size, offset + 16)) fail("max_opcode differs");
            if (info->label_count != word(bytes, size, offset + 20)) fail("label_count differs");
            if (info->function_count != word(bytes, size, offset + 24)) fail("function_count differs");
            if (info->code.size != length - 4 - header) fail("code size differs");
            if (memcmp(info->code.data, bytes + offset + 12 + header, info->code.size) != 0) fail("code bytes differ");
        }
        offset += 8 + ((length + 3) & ~(size_t)3);
    }
    if (!found) fail("no Code chunk");
}

static void probe(const char *path) {
    size_t size = 0;
    unsigned char *bytes = read_file(path, &size);
    BeamAllocDomain *domain = NULL;
    BeamBeamImage *image = NULL;
    if (beam_alloc_domain_create(NULL, &domain) != BEAM_ALLOC_OK) fail("cannot create an allocation domain");
    if (beam_beam_image_create(domain, bytes, size, &image) != BEAM_BEAM_OK) fail("libbeam rejects the BEAM file");
    const BeamBeamImageInfo *info = beam_beam_image_info(image);
    if (!info) fail("no image info");

    printf("FILE %s\n", path);
    for (uint32_t i = 1; i <= info->atom_count; ++i) {
        printf("ATOM %u ", (unsigned)i);
        hex(atom(image, i));
        printf("\n");
    }
    for (uint32_t i = 0; i < info->import_count; ++i) {
        BeamBeamImport value;
        if (beam_beam_image_import(image, i, &value) != BEAM_BEAM_OK) fail("invalid import");
        printf("IMPORT_NAME ");
        hex(atom(image, value.module));
        printf(" ");
        hex(atom(image, value.function));
        printf(" %u\n", (unsigned)value.arity);
    }
    for (uint32_t i = 0; i < info->export_count; ++i) {
        BeamBeamExport value;
        if (beam_beam_image_export(image, i, &value) != BEAM_BEAM_OK) fail("invalid export");
        printf("EXPORT_NAME ");
        hex(atom(image, value.atom));
        printf(" %u\n", (unsigned)value.arity);
    }
    check_code(bytes, size, info);

    beam_beam_image_destroy(image);
    if (beam_alloc_domain_usage(domain).current != 0) fail("the reader leaked memory");
    if (beam_alloc_domain_destroy(domain) != BEAM_ALLOC_OK) fail("cannot destroy the allocation domain");
    free(bytes);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: core_metadata_probe BEAM...\n");
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        current = argv[i];
        probe(argv[i]);
    }
    return 0;
}
