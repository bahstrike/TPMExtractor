// TPMExtractor - unit tests for BAF processing regressions:
//   - animated_extent() on meshless models with k.num_frames == 0xFFFFFFFF (no wrap/hang);
//   - legacy BAF texture with colorBits == 0 and overflowing width*height (rejected cleanly);
//   - same_palette + --palette CMP glow avoidance and no stale process-global glow cache;
//   - mat8_names() collision avoidance across generated 8-bit MAT names;
//   - legacy BAF write-error propagation and single error log on unsafe output names.
// Copyright 2026 TPMExtractor contributors. Licensed under the Apache License,
// Version 2.0 (see LICENSE).
//
// Generic data only. Runs in a new folder under TPMX_TEST_TMP (skipped when unset).
// Exit 0 = pass, 1 = fail, 77 = skipped.

#include "baf.h"
#include "image.h"
#include "jkout.h"
#include "log.h"
#include "options.h"
#include "platform.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace tpmx;

namespace {

int g_checks = 0, g_fail = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_fail;                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                              \
    } while (0)

void put_u16(std::vector<uint8_t>& b, size_t off, uint16_t v)
{
    b[off + 0] = (uint8_t)v;
    b[off + 1] = (uint8_t)(v >> 8);
}

void put_u32(std::vector<uint8_t>& b, size_t off, uint32_t v)
{
    b[off + 0] = (uint8_t)v;
    b[off + 1] = (uint8_t)(v >> 8);
    b[off + 2] = (uint8_t)(v >> 16);
    b[off + 3] = (uint8_t)(v >> 24);
}

void put_f32(std::vector<uint8_t>& b, size_t off, float f)
{
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    put_u32(b, off, u);
}

void put_str(std::vector<uint8_t>& b, size_t off, size_t cap, const char* s)
{
    const size_t n = std::strlen(s);
    std::memcpy(b.data() + off, s, n < cap ? n : cap);
}

void append_zero(std::vector<uint8_t>& b, size_t n) { b.insert(b.end(), n, 0); }

struct MatSpec
{
    std::string name;
    int32_t width = 2;
    int32_t height = 2;
    int32_t bpp = 8;
    int32_t transparent = 0;
    std::vector<uint8_t> pixels;  // if empty and bpp == 8, filled with 1
};

// Builds a minimal valid BAF file (usable by both default and --legacy modes).
std::vector<uint8_t> build_baf_ex(const Palette* cmp_pal, const std::vector<MatSpec>& mats, const char* model_name,
                                  const std::vector<std::string>& key_names, uint32_t key_num_frames,
                                  float draw_scale = 1.0f, uint32_t num_nodes = 1)
{
    std::vector<uint8_t> out(0x120, 0);
    put_u32(out, 0x00, 0x00010001u);  // magic
    put_u32(out, 0x04, 0x120u);       // header size
    put_str(out, 0x08, 32, "test");
    put_f32(out, 0xAC, draw_scale);   // draw scale
    put_u32(out, 0xC4, (uint32_t)mats.size());
    put_u32(out, 0xC8, (uint32_t)key_names.size());
    put_u16(out, 0xCC, cmp_pal ? 1u : 0u);

    if (cmp_pal) {
        const size_t base = out.size();
        append_zero(out, 0x34C);
        put_str(out, base, 32, "pal.cmp");
        std::memcpy(out.data() + base + 0x30, cmp_pal->c, sizeof cmp_pal->c);
    }

    const size_t mats_start = out.size();
    for (const MatSpec& ms : mats) {
        const size_t mbase = out.size();
        append_zero(out, 32 + 0x4C);
        put_str(out, mbase, 32, ms.name.c_str());
        const size_t h = mbase + 32;
        std::memcpy(out.data() + h, "MAT ", 4);
        put_u32(out, h + 0x04, 0x32u);                // version
        put_u32(out, h + 0x08, 2u);                   // type: textured
        put_u32(out, h + 0x0C, 1u);                   // numMaterials (cels)
        put_u32(out, h + 0x10, 1u);                   // numTextures
        put_u32(out, h + 0x18, (uint32_t)ms.bpp);     // colorBits

        // 1 cel (type 8 -> 0x18 + 0x10 ext)
        const size_t cel = out.size();
        append_zero(out, 0x18 + 0x10);
        put_u32(out, cel + 0x00, 8u);

        // 1 texture header (0x18) + mip 0
        const size_t tex = out.size();
        append_zero(out, 0x18);
        put_u32(out, tex + 0x00, (uint32_t)ms.width);
        put_u32(out, tex + 0x04, (uint32_t)ms.height);
        put_u32(out, tex + 0x08, (uint32_t)ms.transparent);
        put_u32(out, tex + 0x14, 1u);  // numMipmaps

        if (ms.bpp > 0) {
            const size_t nbytes = (size_t)ms.width * (size_t)ms.height * (size_t)ms.bpp / 8;
            if (ms.pixels.size() == nbytes) {
                out.insert(out.end(), ms.pixels.begin(), ms.pixels.end());
            } else {
                out.insert(out.end(), nbytes, 1);
            }
        }
    }
    const size_t mats_size = out.size() - mats_start;

    // Model: 0x84 header + 0 meshes + num_nodes hierarchy nodes (0xB4 each)
    const size_t model_start = out.size();
    append_zero(out, 0x84 + (size_t)num_nodes * 0xB4);
    put_str(out, model_start, 32, model_name);
    put_u32(out, model_start + 0x24, 0u);  // num_meshes (meshless)
    put_u32(out, model_start + 0x44, 1u);  // num_geosets
    put_u32(out, model_start + 0x4C, (uint32_t)mats.size());
    put_u32(out, model_start + 0x54, num_nodes);
    put_f32(out, model_start + 0x5C, 1.0f);

    for (uint32_t ni = 0; ni < num_nodes; ni++) {
        const size_t node = model_start + 0x84 + (size_t)ni * 0xB4;
        const std::string nname = ni == 0 ? std::string("root") : ("n" + std::to_string(ni));
        put_str(out, node, 32, nname.c_str());
        put_u32(out, node + 0x48, 1u);           // type
        put_u32(out, node + 0x4C, 0xFFFFFFFFu);  // mesh = -1
        put_u32(out, node + 0x50, 0xFFFFFFFFu);  // parent = -1
        put_u32(out, node + 0x54, 0u);           // num_children
        put_u32(out, node + 0x58, 0xFFFFFFFFu);  // child = -1
        put_u32(out, node + 0x5C, 0xFFFFFFFFu);  // sibling = -1
    }
    const size_t model_size = out.size() - model_start;

    // Optional keys: each 0x40 wrapper + 0x84 header + 1 joint (0x2C) + 1 entry (0x38)
    const size_t keys_start = out.size();
    for (const std::string& kn : key_names) {
        const size_t kstart = out.size();
        const size_t ksize = 0x40 + 0x84 + 0x2C + 0x38;
        append_zero(out, ksize);
        put_u32(out, kstart + 0x00, (uint32_t)ksize);  // block_size
        put_u32(out, kstart + 0x1C, 0u);               // num_extra (sound events)
        const size_t kh = kstart + 0x40;
        put_str(out, kh, 32, kn.c_str());
        put_u32(out, kh + 0x28, 1u);               // num_joints
        put_u32(out, kh + 0x2C, 1u);               // type
        put_f32(out, kh + 0x30, 15.0f);            // fps
        put_u32(out, kh + 0x34, key_num_frames);   // num_frames
        put_u32(out, kh + 0x38, 1u);               // joints
        const size_t jh = kh + 0x84;
        put_str(out, jh, 32, "root");
        put_u32(out, jh + 0x20, 0u);  // node index
        put_u32(out, jh + 0x24, 1u);  // entry count
    }
    const size_t key_size = out.size() - keys_start;

    const uint32_t alloc = (uint32_t)(0x120 + (cmp_pal ? 0x34C : 0) + 4 * mats.size() +
                                      4 * key_names.size() + model_size + key_size);
    put_u32(out, 0xA8, alloc);
    put_u32(out, 0xC0, (uint32_t)model_size);
    put_u32(out, 0xD0, (uint32_t)mats_size);
    put_u32(out, 0xD4, (uint32_t)key_size);
    put_u32(out, 0xE0, (uint32_t)(model_start - 0x120));
    put_u32(out, 0xE4, (uint32_t)(keys_start - 0x120));
    return out;
}

std::vector<uint8_t> build_baf(const Palette* cmp_pal, const std::vector<MatSpec>& mats, const char* model_name,
                               bool include_key, uint32_t key_num_frames)
{
    std::vector<std::string> keys;
    if (include_key)
        keys.push_back("anim.key");
    return build_baf_ex(cmp_pal, mats, model_name, keys, key_num_frames);
}

std::string fresh_folder(const char* name)
{
    const char* tmp = std::getenv("TPMX_TEST_TMP");
    if (!tmp || !*tmp)
        return std::string();
    if (!platform::make_dirs(tmp))
        return std::string();
    for (int n = 0; n < 100000; n++) {
        const std::string d = platform::path_join(tmp, std::string(name) + "_" + std::to_string(n));
        if (platform::make_dir(d) == platform::MkdirResult::Created)
            return d;
    }
    return std::string();
}

std::string make_sub(const std::string& root, const char* name)
{
    const std::string d = platform::path_join(root, name);
    CHECK(platform::make_dirs(d));
    return d;
}

void test_animated_extent_max_frames(const std::string& dir)
{
    const std::string baf_path = platform::path_join(dir, "maxframes.baf");
    const std::string out_dir = make_sub(dir, "maxframes_out");
    const std::vector<uint8_t> baf = build_baf(nullptr, {}, "tiny.3do", true, 0xFFFFFFFFu);
    CHECK(platform::write_file(baf_path, baf));

    Options opts;
    opts.radius.mode = RadiusMode::Animated;
    opts.debug_dumps = false;

    log::reset_counts();
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = process_baf(baf_path, out_dir, opts);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ok);
    CHECK(log::warning_count() == 0);
    CHECK(elapsed_ms < 5000);
    CHECK(platform::is_file(platform::path_join(out_dir, "tiny.3do")));
    CHECK(platform::is_file(platform::path_join(out_dir, "anim.key")));

    // Meshless budget-cap check: work += nodes.size() + 1 per sampled frame triggers the
    // animated-radius budget cap and warning without hanging (4096 nodes * 25 keys * 4096 frames).
    std::vector<std::string> many_keys;
    for (int i = 0; i < 25; i++)
        many_keys.push_back("k" + std::to_string(i) + ".key");
    const std::string cap_path = platform::path_join(dir, "maxframes_cap.baf");
    const std::string cap_out = make_sub(dir, "maxframes_cap_out");
    CHECK(platform::write_file(cap_path, build_baf_ex(nullptr, {}, "cap.3do", many_keys, 0xFFFFFFFFu, 1.0f, 4096)));

    log::reset_counts();
    const auto t1 = std::chrono::steady_clock::now();
    const bool cap_ok = process_baf(cap_path, cap_out, opts);
    const auto cap_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    CHECK(cap_ok);
    CHECK(log::warning_count() >= 1);
    CHECK(cap_ms < 10000);
    CHECK(platform::is_file(platform::path_join(cap_out, "cap.3do")));
}

void test_legacy_colorbits0_overflow(const std::string& dir)
{
    const std::string baf_path = platform::path_join(dir, "cb0.baf");
    const std::string out_dir = make_sub(dir, "cb0_out");
    Palette pal = Palette::grayscale();
    MatSpec ms;
    ms.name = "bad.mat";
    ms.width = 65536;
    ms.height = 65536;
    ms.bpp = 0;
    const std::vector<uint8_t> baf = build_baf(&pal, {ms}, "tiny.3do", false, 0);
    CHECK(platform::write_file(baf_path, baf));

    Options opts;
    apply_legacy(opts);
    opts.debug_dumps = false;

    const bool ok = process_baf(baf_path, out_dir, opts);
    CHECK(!ok);
    CHECK(!platform::exists(platform::path_join(out_dir, "bad.bmp")));
    CHECK(!platform::exists(platform::path_join(out_dir, "bad16.mat")));
}

void test_same_palette_glow_and_no_stale_cache(const std::string& dir)
{
    Palette pal;
    for (int i = 0; i < 256; i++)
        pal.c[i] = Rgb{(uint8_t)(i / 4), (uint8_t)(i / 4), (uint8_t)(i / 4)};
    pal.c[10] = Rgb{255, 0, 0};
    pal.c[11] = Rgb{254, 0, 0};

    // Build a CMP where index 10 glows (constant across all 64 light levels) and 11 does not.
    jk::Cmp cmp;
    std::string err;
    CHECK(jk::build_cmp(pal, jk::CmpBuildOptions(), cmp, &err));
    for (int lv = 0; lv < 64; lv++)
        cmp.light[(size_t)lv * 256 + 10] = 10;
    CHECK(jk::glow_indices(cmp).test(10));
    CHECK(!jk::glow_indices(cmp).test(11));

    const std::string cmp_path = platform::path_join(dir, "target.cmp");
    CHECK(jk::write_cmp(cmp_path, cmp, &err));

    // BAF uses the exact same palette (`same_palette == true`) and a texture filled with index 10.
    MatSpec ms;
    ms.name = "glow.mat";
    ms.width = 2;
    ms.height = 2;
    ms.bpp = 8;
    ms.pixels = {10, 10, 10, 10};
    const std::string baf_path = platform::path_join(dir, "glow.baf");
    CHECK(platform::write_file(baf_path, build_baf(&pal, {ms}, "glow.3do", false, 0)));

    Options opts;
    opts.palette = cmp_path;
    opts.bmp = false;
    opts.mat16 = false;
    opts.debug_dumps = false;

    // Pass 1: explicit precomputed fallback_glow via BafExtras.
    {
        const std::string out1 = make_sub(dir, "glow_out1");
        const jk::IndexSet glow = jk::glow_indices(cmp);
        CHECK(process_baf(baf_path, out1, opts, &pal, BafExtras::from_options(opts, &glow)));
        std::vector<uint8_t> mat8;
        CHECK(platform::read_file(platform::path_join(out1, "glow8.mat"), mat8));
        CHECK(mat8.size() == 76 + 40 + 24 + 4);
        for (size_t i = mat8.size() - 4; i < mat8.size(); i++)
            CHECK(mat8[i] == 11);
    }

    // Pass 2: 4-arg process_baf (reads CMP locally), then overwrite target.cmp at the SAME path
    // with index 10 non-glowing and verify it immediately reflects the updated file (no stale cache).
    {
        const std::string out2 = make_sub(dir, "glow_out2");
        CHECK(process_baf(baf_path, out2, opts, &pal));
        std::vector<uint8_t> mat8;
        CHECK(platform::read_file(platform::path_join(out2, "glow8.mat"), mat8));
        CHECK(mat8.size() == 76 + 40 + 24 + 4);
        for (size_t i = mat8.size() - 4; i < mat8.size(); i++)
            CHECK(mat8[i] == 11);
    }
    {
        jk::Cmp cmp2;
        CHECK(jk::build_cmp(pal, jk::CmpBuildOptions(), cmp2, &err));
        CHECK(!jk::glow_indices(cmp2).test(10));
        CHECK(jk::write_cmp(cmp_path, cmp2, &err));

        const std::string out3 = make_sub(dir, "glow_out3");
        CHECK(process_baf(baf_path, out3, opts, &pal));
        std::vector<uint8_t> mat8;
        CHECK(platform::read_file(platform::path_join(out3, "glow8.mat"), mat8));
        CHECK(mat8.size() == 76 + 40 + 24 + 4);
        for (size_t i = mat8.size() - 4; i < mat8.size(); i++)
            CHECK(mat8[i] == 10);
    }
}

void test_mat8_name_collisions(const std::string& dir)
{
    Palette pal = Palette::grayscale();
    // 1. Distinct colliding raw names disambiguate, while duplicate identical raw names reuse.
    {
        MatSpec m1, m2, m3, m4;
        m1.name = "foo.mat";
        m2.name = "FOO.MAT";
        m3.name = "foo.dat";
        m4.name = "foo8.mat";
        const std::string baf_path = platform::path_join(dir, "collide.baf");
        const std::string out_dir = make_sub(dir, "collide_out");
        CHECK(platform::write_file(baf_path, build_baf(&pal, {m1, m2, m3, m4}, "box.3do", false, 0)));

        Options opts;
        opts.bmp = false;
        opts.mat16 = false;
        opts.debug_dumps = false;
        CHECK(process_baf(baf_path, out_dir, opts));
        CHECK(platform::is_file(platform::path_join(out_dir, "foo8_2.mat")));
        CHECK(platform::is_file(platform::path_join(out_dir, "foo8_3.mat")));
        CHECK(platform::is_file(platform::path_join(out_dir, "foo88.mat")));

        std::vector<uint8_t> model_bytes;
        CHECK(platform::read_file(platform::path_join(out_dir, "box.3do"), model_bytes));
        const std::string model(model_bytes.begin(), model_bytes.end());
        CHECK(model.find("0: foo8_2.mat") != std::string::npos);
        CHECK(model.find("1: foo8_2.mat") != std::string::npos);
        CHECK(model.find("2: foo8_3.mat") != std::string::npos);
        CHECK(model.find("3: foo88.mat") != std::string::npos);
    }

    // 2. Repeated identical raw names (like retail lamproid.baf) reuse <base>8.mat with no warning.
    {
        MatSpec d1, d2;
        d1.name = "bar.mat";
        d2.name = "bar.mat";
        const std::string baf_path = platform::path_join(dir, "dup.baf");
        const std::string out_dir = make_sub(dir, "dup_out");
        CHECK(platform::write_file(baf_path, build_baf(&pal, {d1, d2}, "dup.3do", false, 0)));

        Options opts;
        opts.bmp = false;
        opts.mat16 = false;
        opts.debug_dumps = false;
        log::reset_counts();
        CHECK(process_baf(baf_path, out_dir, opts));
        CHECK(log::warning_count() == 0);
        CHECK(platform::is_file(platform::path_join(out_dir, "bar8.mat")));
        CHECK(!platform::exists(platform::path_join(out_dir, "bar8_2.mat")));

        std::vector<uint8_t> model_bytes;
        CHECK(platform::read_file(platform::path_join(out_dir, "dup.3do"), model_bytes));
        const std::string model(model_bytes.begin(), model_bytes.end());
        CHECK(model.find("0: bar8.mat") != std::string::npos);
        CHECK(model.find("1: bar8.mat") != std::string::npos);
    }
}

void test_all_glow_palette_rejected(const std::string& dir)
{
    // Every non-zero entry is bright (> min_channel) so glow_indices() marks all 1..255 glowing.
    Palette pal;
    pal.c[0] = Rgb{0, 0, 0};
    for (int i = 1; i < 256; i++)
        pal.c[i] = Rgb{255, (uint8_t)i, (uint8_t)(255 - i)};
    jk::Cmp cmp;
    std::string err;
    CHECK(jk::build_cmp(pal, jk::CmpBuildOptions(), cmp, &err));
    // Mark every index 0..255 as constant across all 64 light levels.
    for (int lv = 0; lv < 64; lv++)
        for (int i = 0; i < 256; i++)
            cmp.light[(size_t)lv * 256 + (size_t)i] = (uint8_t)i;
    const jk::IndexSet glow = jk::glow_indices(cmp);
    CHECK(!glow.test(0) && glow.count() == 255);

    const std::string cmp_path = platform::path_join(dir, "allglow.cmp");
    CHECK(jk::write_cmp(cmp_path, cmp, &err));

    Options opts;
    opts.palette = cmp_path;
    opts.bmp = false;
    opts.mat16 = false;
    opts.debug_dumps = false;

    const int sides[2] = {4, 16};  // 4x4 (1 mip, <= 8x8) and 16x16 (generated mips)
    for (int side : sides) {
        MatSpec ms;
        ms.name = "allglow.mat";
        ms.width = side;
        ms.height = side;
        ms.bpp = 8;
        ms.pixels.assign((size_t)side * (size_t)side, 200);
        const std::string tag = "allglow_" + std::to_string(side);
        const std::string baf_path = platform::path_join(dir, tag + ".baf");
        const std::string out_dir = make_sub(dir, (tag + "_out").c_str());
        CHECK(platform::write_file(baf_path, build_baf(&pal, {ms}, "allglow.3do", false, 0)));

        log::reset_counts();
        CHECK(!process_baf(baf_path, out_dir, opts, &pal, BafExtras::from_options(opts, &glow)));
        CHECK(log::warning_count() == 0);
        CHECK(log::error_count() >= 1);
        CHECK(!platform::exists(platform::path_join(out_dir, "allglow8.mat")));
    }
}

void test_debug_dump_case_collision(const std::string& dir)
{
    Palette pal = Palette::grayscale();
    const std::string baf_path = platform::path_join(dir, "case_dbg.baf");
    const std::string out_dir = make_sub(dir, "case_dbg_out");
    CHECK(platform::write_file(baf_path, build_baf_ex(&pal, {}, "hero.3do", {"wave.key", "WAVE.key"}, 4, 2.0f)));

    Options opts;
    opts.bmp = false;
    opts.mat16 = false;
    opts.mat8 = false;
    opts.debug_dumps = true;
    CHECK(process_baf(baf_path, out_dir, opts));
    CHECK(platform::list_dir(out_dir, "*.key.txt").size() == 1);
    CHECK(platform::list_dir(out_dir, "*_s200.key").size() == 1);
}

void test_legacy_errors(const std::string& dir)
{
    Palette pal = Palette::grayscale();

    // 1. Write failure in legacy_loadmodel must propagate as process_baf() == false.
    {
        const std::string baf_path = platform::path_join(dir, "leg_err.baf");
        const std::string out_dir = make_sub(dir, "leg_err_out");
        CHECK(platform::write_file(baf_path, build_baf(&pal, {}, "hero.3do", false, 0)));
        // Block hero.3do with an existing directory so TextWriter::open fails.
        CHECK(platform::make_dir(platform::path_join(out_dir, "hero.3do")) == platform::MkdirResult::Created);

        Options opts;
        apply_legacy(opts);
        opts.debug_dumps = false;
        CHECK(!process_baf(baf_path, out_dir, opts));
    }

    // 2. Unsafe model name in --legacy must fail with exactly 1 error (no duplicate catch error).
    {
        const std::string baf_path = platform::path_join(dir, "leg_unsafe.baf");
        const std::string out_dir = make_sub(dir, "leg_unsafe_out");
        CHECK(platform::write_file(baf_path, build_baf(&pal, {}, "../escape.3do", false, 0)));

        Options opts;
        apply_legacy(opts);
        opts.debug_dumps = false;

        log::reset_counts();
        CHECK(!process_baf(baf_path, out_dir, opts));
        CHECK(log::error_count() == 1);
    }

    // 3. Write failure in legacy_loadkey must propagate as process_baf() == false.
    {
        const std::string baf_path = platform::path_join(dir, "leg_key_err.baf");
        const std::string out_dir = make_sub(dir, "leg_key_err_out");
        CHECK(platform::write_file(baf_path, build_baf(&pal, {}, "hero.3do", true, 4)));
        CHECK(platform::make_dir(platform::path_join(out_dir, "anim.key")) == platform::MkdirResult::Created);

        Options opts;
        apply_legacy(opts);
        opts.debug_dumps = false;
        CHECK(!process_baf(baf_path, out_dir, opts));
    }
}

// Runs last: redirects stderr to a file to verify write_cmp/write_mat8 errors do not double-prefix the path.
void test_write_error_no_duplicate_prefix(const std::string& dir)
{
    Palette pal = Palette::grayscale();
    MatSpec ms;
    ms.name = "box.mat";
    ms.width = 4;
    ms.height = 4;
    ms.bpp = 8;
    const std::string baf_path = platform::path_join(dir, "dup_prefix.baf");
    const std::string out_dir = make_sub(dir, "dup_prefix_out");
    CHECK(platform::write_file(baf_path, build_baf(&pal, {ms}, "box.3do", false, 0)));
    const std::string cmp_blk = platform::path_join(out_dir, "pal.cmp");
    const std::string mat8_blk = platform::path_join(out_dir, "box8.mat");
    CHECK(platform::make_dir(cmp_blk) == platform::MkdirResult::Created);
    CHECK(platform::make_dir(mat8_blk) == platform::MkdirResult::Created);

    const std::string err_log = platform::path_join(dir, "dup_prefix_stderr.txt");
    std::fflush(stderr);
    const bool redirected = std::freopen(err_log.c_str(), "w", stderr) != nullptr;
    CHECK(redirected);
    if (!redirected)
        return;

    Options opts;
    opts.bmp = false;
    opts.mat16 = false;
    opts.debug_dumps = false;
    log::set_verbosity(-1);
    const bool ok = process_baf(baf_path, out_dir, opts);
    std::fflush(stderr);
    log::set_verbosity(-2);

    std::vector<uint8_t> raw;
    CHECK(platform::read_file(err_log, raw));
    const std::string text(raw.begin(), raw.end());
    const int failed_before = g_fail;
    CHECK(!ok);
    CHECK(text.find(cmp_blk) != std::string::npos);
    CHECK(text.find(mat8_blk) != std::string::npos);
    CHECK(text.find(cmp_blk + ": " + cmp_blk) == std::string::npos);
    CHECK(text.find(mat8_blk + ": " + mat8_blk) == std::string::npos);
    if (g_fail != failed_before)
        std::printf("unit_baf: duplicate-prefix check failed (stderr: \"%s\")\n", text.c_str());
}

} // namespace

int main()
{
    const std::string dir = fresh_folder("unit_baf");
    if (dir.empty()) {
        std::printf("unit_baf: TPMX_TEST_TMP not set or not writable: skipped\n");
        return 77;
    }
    const int saved = log::verbosity();
    log::set_verbosity(-2);
    test_animated_extent_max_frames(dir);
    test_legacy_colorbits0_overflow(dir);
    test_same_palette_glow_and_no_stale_cache(dir);
    test_mat8_name_collisions(dir);
    test_all_glow_palette_rejected(dir);
    test_debug_dump_case_collision(dir);
    test_legacy_errors(dir);
    test_write_error_no_duplicate_prefix(dir);
    log::set_verbosity(saved);
    std::printf("unit_baf: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
