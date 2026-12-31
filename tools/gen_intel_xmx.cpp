// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
// Zero-SDK pure-C++ SPIR-V 1.6 VK_KHR_cooperative_matrix (Intel Arc XMX DPAS) shader generator.
// Emits validated SPIR-V binaries for all 31 closed FP8-island passes (mlfi_4k_pass156..186)
// across all 3 FP16xFP16->FP32 cooperative matrix tile shapes:
//   - Variant 0: 8x16x16  (Intel Arc Battlemage / Lunar Lake / Panther Lake / Alchemist SIMD16)
//   - Variant 1: 8x8x16   (Intel Arc Alchemist SIMD8 fallback)
//   - Variant 2: 16x16x16 (AMD RDNA 3 ForceVulkanXMX=1 & 16x16x16 GPUs)
//   - Variant 3: Common   (15 tile-agnostic 1D border-zeroing odd passes)

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#include <unordered_map>

namespace {

static constexpr uint32_t SCRATCH_FP16_BASE = 58397248u;
static inline uint32_t initFp16Off(uint32_t origOff) {
    return 10657152u + 2u * (origOff - 10385664u);
}

// ============================================================================
// Minimal Clean SPIR-V 1.6 Binary Builder (Zero External Dependencies)
// ============================================================================
namespace spv {
    static constexpr uint32_t MAGIC   = 0x07230203u;
    static constexpr uint32_t VERSION = 0x00010600u; // SPIR-V 1.6 (Vulkan 1.3)

    // Opcodes
    enum Op : uint16_t {
        OpExtension                  = 10,
        OpExtInstImport              = 11,
        OpExtInst                    = 12,
        OpMemoryModel                = 14,
        OpEntryPoint                 = 15,
        OpExecutionMode              = 16,
        OpCapability                 = 17,
        OpExecutionModeId            = 331,
        OpTypeVoid                   = 19,
        OpTypeBool                   = 20,
        OpTypeInt                    = 21,
        OpTypeFloat                  = 22,
        OpTypeVector                 = 23,
        OpTypeArray                  = 28,
        OpTypeRuntimeArray           = 29,
        OpTypeStruct                 = 30,
        OpTypePointer                = 32,
        OpTypeFunction               = 33,
        OpConstant                   = 43,
        OpConstantNull               = 46,
        OpSpecConstant               = 50,
        OpSpecConstantComposite      = 52,
        OpFunction                   = 54,
        OpFunctionEnd                = 56,
        OpVariable                   = 59,
        OpLoad                       = 61,
        OpStore                      = 62,
        OpAccessChain                = 65,
        OpDecorate                   = 71,
        OpMemberDecorate             = 72,
        OpCompositeExtract           = 81,
        OpFConvert                   = 115,
        OpIAdd                       = 128,
        OpFAdd                       = 129,
        OpISub                       = 130,
        OpIMul                       = 132,
        OpFMul                       = 133,
        OpUDiv                       = 134,
        OpUMod                       = 137,
        OpLogicalOr                  = 166,
        OpLogicalAnd                 = 167,
        OpSelect                     = 169,
        OpIEqual                     = 170,
        OpUGreaterThanEqual          = 174,
        OpULessThan                  = 176,
        OpFOrdGreaterThan            = 186,
        OpShiftRightLogical          = 194,
        OpShiftLeftLogical           = 196,
        OpBitwiseOr                  = 197,
        OpBitwiseAnd                 = 199,
        OpControlBarrier             = 224,
        OpPhi                        = 245,
        OpLoopMerge                  = 246,
        OpSelectionMerge             = 247,
        OpLabel                      = 248,
        OpBranch                     = 249,
        OpBranchConditional          = 250,
        OpReturn                     = 253,
        OpTypeCooperativeMatrixKHR   = 4456,
        OpCooperativeMatrixLoadKHR   = 4457,
        OpCooperativeMatrixStoreKHR  = 4458,
        OpCooperativeMatrixMulAddKHR = 4459,
    };

    enum Cap : uint32_t {
        CapShader                        = 1,
        CapFloat16                       = 9,
        CapStorageBuffer16BitAccess      = 4433,
        CapVulkanMemoryModel             = 5345,
        CapVulkanMemoryModelDeviceScope  = 5346,
        CapCooperativeMatrixKHR          = 6022,
    };

    enum StorageClass : uint32_t {
        SC_Input         = 1,
        SC_Workgroup     = 4,
        SC_Function      = 7,
        SC_PushConstant  = 9,
        SC_StorageBuffer = 12,
    };

    enum Decoration : uint32_t {
        DecSpecId        = 1,
        DecBlock         = 2,
        DecArrayStride   = 6,
        DecBuiltIn       = 11,
        DecNonWritable   = 24,
        DecBinding       = 33,
        DecDescriptorSet = 34,
        DecOffset        = 35,
    };

    enum BuiltIn : uint32_t {
        BI_WorkgroupSize        = 25,
        BI_WorkgroupId          = 26,
        BI_GlobalInvocationId   = 28,
        BI_LocalInvocationIndex = 29,
    };

    struct Builder {
        uint32_t nextId = 1;
        std::vector<uint32_t> caps, exts, imports, memModel, entryPts, execModes, decors, typesConsts, funcBody;
        std::vector<uint32_t> entryVars;
        std::unordered_map<uint32_t, uint32_t> u32Consts;
        std::unordered_map<uint32_t, uint32_t> f32Consts;

        // Cached common types & globals
        uint32_t tVoid=0, tBool=0, tU32=0, tF32=0, tF16=0, tV3U32=0, tV4U32=0;
        uint32_t pInV3U32=0, pInU32=0, pFnU32=0, pFnF32=0, pSbF16=0, pSbF32=0, pSbU32=0, pWgF16=0, pWgF32=0, pPcU32=0;
        uint32_t glslExt=0;
        uint32_t vWgId=0, vLocIdx=0, vGlobId=0, vPc=0;
        uint32_t vInitHalf=0, vInitFloat=0, vScrHalf=0, vScrUint=0;
        uint32_t idSpecLocalX=0;

        // Cooperative matrix types for current tile (M, N, K=16)
        uint32_t tileM=16, tileN=16, tileK=16;
        uint32_t tMatA=0, tMatB=0, tMatC=0, cNullMatC=0;
        uint32_t vLdsC=0, vLdsY=0, vLdsH=0, vLdsX0=0;
        uint32_t tArrF32_256=0, tArrF16_256=0;

        uint32_t allocId() { return nextId++; }

        static void emitOp(std::vector<uint32_t>& dst, uint16_t op, std::initializer_list<uint32_t> args) {
            uint32_t wc = (uint32_t)(args.size() + 1);
            dst.push_back((wc << 16) | (uint32_t)op);
            for (uint32_t a : args) dst.push_back(a);
        }
        static void emitOpVec(std::vector<uint32_t>& dst, uint16_t op, const std::vector<uint32_t>& args) {
            uint32_t wc = (uint32_t)(args.size() + 1);
            dst.push_back((wc << 16) | (uint32_t)op);
            for (uint32_t a : args) dst.push_back(a);
        }
        static void appendStr(std::vector<uint32_t>& dst, const char* s) {
            size_t len = strlen(s) + 1; // include NUL
            size_t words = (len + 3) / 4;
            for (size_t i = 0; i < words; ++i) {
                uint32_t w = 0;
                for (size_t b = 0; b < 4; ++b) {
                    size_t idx = i * 4 + b;
                    if (idx < len) w |= ((uint32_t)(uint8_t)s[idx]) << (b * 8);
                }
                dst.push_back(w);
            }
        }
        static void emitStrOp(std::vector<uint32_t>& dst, uint16_t op, std::initializer_list<uint32_t> prefix, const char* s, std::initializer_list<uint32_t> suffix = {}) {
            std::vector<uint32_t> args(prefix.begin(), prefix.end());
            appendStr(args, s);
            args.insert(args.end(), suffix.begin(), suffix.end());
            emitOpVec(dst, op, args);
        }

        uint32_t cU32(uint32_t v) {
            auto it = u32Consts.find(v);
            if (it != u32Consts.end()) return it->second;
            uint32_t id = allocId();
            emitOp(typesConsts, OpConstant, {tU32, id, v});
            u32Consts[v] = id;
            return id;
        }
        uint32_t cF32(float f) {
            uint32_t bits = 0; memcpy(&bits, &f, 4);
            auto it = f32Consts.find(bits);
            if (it != f32Consts.end()) return it->second;
            uint32_t id = allocId();
            emitOp(typesConsts, OpConstant, {tF32, id, bits});
            f32Consts[bits] = id;
            return id;
        }

        uint32_t declareStorageBuf(uint32_t elemType, uint32_t strideBytes, uint32_t binding, bool readOnly) {
            uint32_t tArr = allocId();
            emitOp(typesConsts, OpTypeRuntimeArray, {tArr, elemType});
            emitOp(decors, OpDecorate, {tArr, DecArrayStride, strideBytes});

            uint32_t tStruct = allocId();
            emitOp(typesConsts, OpTypeStruct, {tStruct, tArr});
            emitOp(decors, OpDecorate, {tStruct, DecBlock});
            emitOp(decors, OpMemberDecorate, {tStruct, 0u, DecOffset, 0u});
            if (readOnly) emitOp(decors, OpMemberDecorate, {tStruct, 0u, DecNonWritable});

            uint32_t tPtr = allocId();
            emitOp(typesConsts, OpTypePointer, {tPtr, SC_StorageBuffer, tStruct});
            uint32_t varId = allocId();
            emitOp(typesConsts, OpVariable, {tPtr, varId, SC_StorageBuffer});
            emitOp(decors, OpDecorate, {varId, DecDescriptorSet, 0u});
            emitOp(decors, OpDecorate, {varId, DecBinding, binding});
            entryVars.push_back(varId);
            return varId;
        }

        uint32_t declareWorkgroupArray(uint32_t elemType, uint32_t count) {
            uint32_t tArr = allocId();
            emitOp(typesConsts, OpTypeArray, {tArr, elemType, cU32(count)});
            uint32_t tPtr = allocId();
            emitOp(typesConsts, OpTypePointer, {tPtr, SC_Workgroup, tArr});
            uint32_t varId = allocId();
            emitOp(typesConsts, OpVariable, {tPtr, varId, SC_Workgroup});
            entryVars.push_back(varId);
            return varId;
        }

        void initCommon(bool useCoopMat, uint32_t M, uint32_t N, uint32_t K,
                        uint32_t ldsYCount, uint32_t ldsHCount, bool needLdsX0) {
            tileM = M; tileN = N; tileK = K;

            emitOp(caps, OpCapability, {CapShader});
            emitOp(caps, OpCapability, {CapVulkanMemoryModel});
            emitOp(caps, OpCapability, {CapVulkanMemoryModelDeviceScope});
            if (useCoopMat) {
                emitOp(caps, OpCapability, {CapFloat16});
                emitOp(caps, OpCapability, {CapStorageBuffer16BitAccess});
                emitOp(caps, OpCapability, {CapCooperativeMatrixKHR});
                emitStrOp(exts, OpExtension, {}, "SPV_KHR_16bit_storage");
                emitStrOp(exts, OpExtension, {}, "SPV_KHR_cooperative_matrix");
            }
            emitStrOp(exts, OpExtension, {}, "SPV_KHR_vulkan_memory_model");

            glslExt = allocId();
            emitStrOp(imports, OpExtInstImport, {glslExt}, "GLSL.std.450");
            emitOp(memModel, OpMemoryModel, {0u /*Logical*/, 3u /*Vulkan*/});

            tVoid  = allocId(); emitOp(typesConsts, OpTypeVoid, {tVoid});
            tBool  = allocId(); emitOp(typesConsts, OpTypeBool, {tBool});
            tU32   = allocId(); emitOp(typesConsts, OpTypeInt,  {tU32, 32u, 0u});
            tF32   = allocId(); emitOp(typesConsts, OpTypeFloat,{tF32, 32u});
            if (useCoopMat) {
                tF16 = allocId(); emitOp(typesConsts, OpTypeFloat, {tF16, 16u});
            }
            tV3U32 = allocId(); emitOp(typesConsts, OpTypeVector, {tV3U32, tU32, 3u});
            tV4U32 = allocId(); emitOp(typesConsts, OpTypeVector, {tV4U32, tU32, 4u});

            pInV3U32 = allocId(); emitOp(typesConsts, OpTypePointer, {pInV3U32, SC_Input, tV3U32});
            pInU32   = allocId(); emitOp(typesConsts, OpTypePointer, {pInU32,   SC_Input, tU32});
            pFnU32   = allocId(); emitOp(typesConsts, OpTypePointer, {pFnU32,   SC_Function, tU32});
            pFnF32   = allocId(); emitOp(typesConsts, OpTypePointer, {pFnF32,   SC_Function, tF32});
            pSbU32   = allocId(); emitOp(typesConsts, OpTypePointer, {pSbU32,   SC_StorageBuffer, tU32});
            pSbF32   = allocId(); emitOp(typesConsts, OpTypePointer, {pSbF32,   SC_StorageBuffer, tF32});
            pPcU32   = allocId(); emitOp(typesConsts, OpTypePointer, {pPcU32,   SC_PushConstant, tU32});
            if (useCoopMat) {
                pSbF16 = allocId(); emitOp(typesConsts, OpTypePointer, {pSbF16, SC_StorageBuffer, tF16});
                pWgF16 = allocId(); emitOp(typesConsts, OpTypePointer, {pWgF16, SC_Workgroup, tF16});
                pWgF32 = allocId(); emitOp(typesConsts, OpTypePointer, {pWgF32, SC_Workgroup, tF32});
            }

            // Runtime-specializable WorkgroupSize X via SpecConstant (SpecId=0 -> subgroupSize: 8, 16, or 32)
            // Bound to entry point via SPIR-V 1.6 OpExecutionModeId LocalSizeId (38).
            if (useCoopMat) {
                idSpecLocalX = allocId();
                emitOp(typesConsts, OpSpecConstant, {tU32, idSpecLocalX, 32u});
                emitOp(decors, OpDecorate, {idSpecLocalX, DecSpecId, 0u});
            }

            // BuiltIn inputs
            vWgId = allocId();
            emitOp(typesConsts, OpVariable, {pInV3U32, vWgId, SC_Input});
            emitOp(decors, OpDecorate, {vWgId, DecBuiltIn, BI_WorkgroupId});
            entryVars.push_back(vWgId);

            if (useCoopMat) {
                vLocIdx = allocId();
                emitOp(typesConsts, OpVariable, {pInU32, vLocIdx, SC_Input});
                emitOp(decors, OpDecorate, {vLocIdx, DecBuiltIn, BI_LocalInvocationIndex});
                entryVars.push_back(vLocIdx);
            } else {
                vGlobId = allocId();
                emitOp(typesConsts, OpVariable, {pInV3U32, vGlobId, SC_Input});
                emitOp(decors, OpDecorate, {vGlobId, DecBuiltIn, BI_GlobalInvocationId});
                entryVars.push_back(vGlobId);
            }

            // PushConstant block: { uint tszX, uint tszY, uint pad0, uint pad1 }
            {
                uint32_t tPcStruct = allocId();
                emitOp(typesConsts, OpTypeStruct, {tPcStruct, tU32, tU32, tU32, tU32});
                emitOp(decors, OpDecorate, {tPcStruct, DecBlock});
                emitOp(decors, OpMemberDecorate, {tPcStruct, 0u, DecOffset, 0u});
                emitOp(decors, OpMemberDecorate, {tPcStruct, 1u, DecOffset, 4u});
                emitOp(decors, OpMemberDecorate, {tPcStruct, 2u, DecOffset, 8u});
                emitOp(decors, OpMemberDecorate, {tPcStruct, 3u, DecOffset, 12u});
                uint32_t tPcPtr = allocId();
                emitOp(typesConsts, OpTypePointer, {tPcPtr, SC_PushConstant, tPcStruct});
                vPc = allocId();
                emitOp(typesConsts, OpVariable, {tPcPtr, vPc, SC_PushConstant});
                entryVars.push_back(vPc);
            }

            // Storage Buffers (DescriptorSet 0):
            //   binding 0: InitHalf    (float16_t[])
            //   binding 1: InitFloat   (float[])
            //   binding 2: ScratchHalf (float16_t[])
            //   binding 3: ScratchUint (uint[])
            if (useCoopMat) {
                vInitHalf  = declareStorageBuf(tF16, 2u, 0u, true);
                vInitFloat = declareStorageBuf(tF32, 4u, 1u, true);
                vScrHalf   = declareStorageBuf(tF16, 2u, 2u, false);

                // Cooperative Matrix types (Scope = Subgroup = 3)
                uint32_t cSubgroup = cU32(3u);
                tMatA = allocId(); emitOp(typesConsts, OpTypeCooperativeMatrixKHR, {tMatA, tF16, cSubgroup, cU32(M), cU32(K), cU32(0u) /*MatrixA*/});
                tMatB = allocId(); emitOp(typesConsts, OpTypeCooperativeMatrixKHR, {tMatB, tF16, cSubgroup, cU32(K), cU32(N), cU32(1u) /*MatrixB*/});
                tMatC = allocId(); emitOp(typesConsts, OpTypeCooperativeMatrixKHR, {tMatC, tF32, cSubgroup, cU32(M), cU32(N), cU32(2u) /*Accumulator*/});
                cNullMatC = allocId(); emitOp(typesConsts, OpConstantNull, {tMatC, cNullMatC});

                // Shared memory staging arrays
                vLdsC = declareWorkgroupArray(tF32, 256u);
                if (ldsYCount > 0) vLdsY = declareWorkgroupArray(tF16, ldsYCount * 256u);
                if (ldsHCount > 0) vLdsH = declareWorkgroupArray(tF16, ldsHCount * 256u);
                if (needLdsX0)     vLdsX0 = declareWorkgroupArray(tF16, 256u);
            } else {
                vScrUint = declareStorageBuf(tU32, 4u, 3u, false);
            }
        }

        uint32_t mainFnId = 0;
        uint32_t beginMain(bool fixedLocal32 = false) {
            uint32_t tFn = allocId();
            emitOp(typesConsts, OpTypeFunction, {tFn, tVoid});
            mainFnId = allocId();

            // OpEntryPoint GLCompute %main "main" <interface vars...>
            std::vector<uint32_t> ep = {5u /*GLCompute*/, mainFnId};
            appendStr(ep, "main");
            for (uint32_t v : entryVars) ep.push_back(v);
            emitOpVec(entryPts, OpEntryPoint, ep);

            if (fixedLocal32) {
                emitOp(execModes, OpExecutionMode, {mainFnId, 17u /*LocalSize*/, 32u, 1u, 1u});
            } else {
                emitOp(execModes, OpExecutionModeId, {mainFnId, 38u /*LocalSizeId*/, idSpecLocalX, cU32(1u), cU32(1u)});
            }

            emitOp(funcBody, OpFunction, {tVoid, mainFnId, 0u, tFn});
            uint32_t entryLbl = allocId();
            emitOp(funcBody, OpLabel, {entryLbl});
            return entryLbl;
        }

        void endMain() {
            emitOp(funcBody, OpReturn, {});
            emitOp(funcBody, OpFunctionEnd, {});
        }

        // Scalar / Arithmetic emission helpers
        uint32_t load(uint32_t ty, uint32_t ptr) {
            uint32_t r = allocId(); emitOp(funcBody, OpLoad, {ty, r, ptr}); return r;
        }
        void store(uint32_t ptr, uint32_t val) {
            emitOp(funcBody, OpStore, {ptr, val});
        }
        uint32_t ac1(uint32_t ptrTy, uint32_t base, uint32_t i0) {
            uint32_t r = allocId(); emitOp(funcBody, OpAccessChain, {ptrTy, r, base, i0}); return r;
        }
        uint32_t ac2(uint32_t ptrTy, uint32_t base, uint32_t i0, uint32_t i1) {
            uint32_t r = allocId(); emitOp(funcBody, OpAccessChain, {ptrTy, r, base, i0, i1}); return r;
        }
        uint32_t extract(uint32_t ty, uint32_t vec, uint32_t idx) {
            uint32_t r = allocId(); emitOp(funcBody, OpCompositeExtract, {ty, r, vec, idx}); return r;
        }
        uint32_t uAdd(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpIAdd, {tU32, r, a, b}); return r; }
        uint32_t uSub(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpISub, {tU32, r, a, b}); return r; }
        uint32_t uMul(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpIMul, {tU32, r, a, b}); return r; }
        uint32_t uDiv(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpUDiv, {tU32, r, a, b}); return r; }
        uint32_t uMod(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpUMod, {tU32, r, a, b}); return r; }
        uint32_t uShl(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpShiftLeftLogical,  {tU32, r, a, b}); return r; }
        uint32_t uShr(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpShiftRightLogical, {tU32, r, a, b}); return r; }
        uint32_t uOr (uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpBitwiseOr,  {tU32, r, a, b}); return r; }
        uint32_t uAnd(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpBitwiseAnd, {tU32, r, a, b}); return r; }
        uint32_t uMin(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpExtInst, {tU32, r, glslExt, 38u /*UMin*/, a, b}); return r; }

        uint32_t fAdd(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpFAdd, {tF32, r, a, b}); return r; }
        uint32_t fMul(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpFMul, {tF32, r, a, b}); return r; }
        uint32_t fMax(uint32_t a, uint32_t b) { uint32_t r = allocId(); emitOp(funcBody, OpExtInst, {tF32, r, glslExt, 40u /*FMax*/, a, b}); return r; }
        uint32_t f16To32(uint32_t x) { uint32_t r = allocId(); emitOp(funcBody, OpFConvert, {tF32, r, x}); return r; }
        uint32_t f32To16(uint32_t x) { uint32_t r = allocId(); emitOp(funcBody, OpFConvert, {tF16, r, x}); return r; }

        uint32_t cmpULt(uint32_t a, uint32_t b)  { uint32_t r = allocId(); emitOp(funcBody, OpULessThan, {tBool, r, a, b}); return r; }
        uint32_t cmpUGe(uint32_t a, uint32_t b)  { uint32_t r = allocId(); emitOp(funcBody, OpUGreaterThanEqual, {tBool, r, a, b}); return r; }
        uint32_t cmpEq (uint32_t a, uint32_t b)  { uint32_t r = allocId(); emitOp(funcBody, OpIEqual, {tBool, r, a, b}); return r; }
        uint32_t cmpFGt(uint32_t a, uint32_t b)  { uint32_t r = allocId(); emitOp(funcBody, OpFOrdGreaterThan, {tBool, r, a, b}); return r; }
        uint32_t bOr   (uint32_t a, uint32_t b)  { uint32_t r = allocId(); emitOp(funcBody, OpLogicalOr, {tBool, r, a, b}); return r; }
        uint32_t sel   (uint32_t ty, uint32_t cond, uint32_t tv, uint32_t fv) {
            uint32_t r = allocId(); emitOp(funcBody, OpSelect, {ty, r, cond, tv, fv}); return r;
        }
        void wgBarrier() {
            // Execution=Workgroup(2), Memory=Workgroup(2), Semantics=AcquireRelease(0x8)|WorkgroupMemory(0x100)=0x108
            emitOp(funcBody, OpControlBarrier, {cU32(2u), cU32(2u), cU32(0x108u)});
        }

        // Address helpers for InitHalf (elem=2B), InitFloat (elem=4B), ScratchHalf (elem=2B)
        uint32_t ptrInitHalf(uint32_t halfIdx)  { return ac2(pSbF16, vInitHalf,  cU32(0u), halfIdx); }
        uint32_t ptrInitFloat(uint32_t fIdx)    { return ac2(pSbF32, vInitFloat, cU32(0u), fIdx); }
        uint32_t ptrScrHalf(uint32_t halfIdx)   { return ac2(pSbF16, vScrHalf,   cU32(0u), halfIdx); }
        uint32_t ptrScrUint(uint32_t uIdx)      { return ac2(pSbU32, vScrUint,   cU32(0u), uIdx); }
        uint32_t ptrLdsC(uint32_t idx)          { return ac1(pWgF32, vLdsC,  idx); }
        uint32_t ptrLdsY(uint32_t idx)          { return ac1(pWgF16, vLdsY,  idx); }
        uint32_t ptrLdsH(uint32_t idx)          { return ac1(pWgF16, vLdsH,  idx); }
        uint32_t ptrLdsX0(uint32_t idx)         { return ac1(pWgF16, vLdsX0, idx); }

        // ScrFp16(origByteOff) in half-element index = (58397248 >> 1) + origByteOff = 29198624 + origByteOff!
        // Because ScrFp16_bytes = 58397248 + 2 * origByteOff -> divide by 2 = 29198624 + origByteOff!
        uint32_t scrFp16HalfIdx(uint32_t origByteOff) {
            return uAdd(cU32(SCRATCH_FP16_BASE >> 1u), origByteOff);
        }

        // ====================================================================
        // Tile-Agnostic 16x16 Cooperative Matrix Accumulator
        // Supports 16x16x16 (1x1), 8x16x16 (2x1), 8x8x16 (2x2) seamlessly!
        // ====================================================================
        struct Acc16 {
            uint32_t mTiles = 1;
            uint32_t nTiles = 1;
            uint32_t id[2][2] = {};
        };

        Acc16 zeroAcc16() {
            Acc16 a{};
            a.mTiles = 16u / tileM;
            a.nTiles = 16u / tileN;
            for (uint32_t mt = 0; mt < a.mTiles; ++mt)
                for (uint32_t nt = 0; nt < a.nTiles; ++nt)
                    a.id[mt][nt] = cNullMatC;
            return a;
        }

        // Accumulate A (16x16 RowMajor FP16 in InitHalf) * B (16x16 ColumnMajor FP16 in ScratchHalf or Workgroup LDS)
        // aHalfBase: element index (byteOff >> 1) in InitHalf; aStrideElems: 16 (normal) or 64 (pass176)
        // bHalfBase: element index in ScratchHalf (if bLdsVar==0) or Workgroup array bLdsVar; bStrideElems: 16 or 32
        void mma16(Acc16& acc, uint32_t aHalfBase, uint32_t aStrideElems,
                   uint32_t bLdsVar, uint32_t bHalfBase, uint32_t bStrideElems) {
            uint32_t cRowMajor = cU32(0u);
            uint32_t cColMajor = cU32(1u);
            uint32_t aStrId = cU32(aStrideElems);
            uint32_t bStrId = cU32(bStrideElems);

            // Load A sub-tiles (mTiles: 1 or 2)
            uint32_t matA[2] = {};
            for (uint32_t mt = 0; mt < acc.mTiles; ++mt) {
                uint32_t aOff = (mt == 0) ? aHalfBase : uAdd(aHalfBase, cU32(mt * tileM * aStrideElems));
                uint32_t aPtr = ptrInitHalf(aOff);
                matA[mt] = allocId();
                emitOp(funcBody, OpCooperativeMatrixLoadKHR, {tMatA, matA[mt], aPtr, cRowMajor, aStrId});
            }
            // Load B sub-tiles (nTiles: 1 or 2)
            uint32_t matB[2] = {};
            for (uint32_t nt = 0; nt < acc.nTiles; ++nt) {
                uint32_t bOff = (nt == 0) ? bHalfBase : uAdd(bHalfBase, cU32(nt * tileN * bStrideElems));
                uint32_t bPtr = (bLdsVar == 0u) ? ptrScrHalf(bOff) : ac1(pWgF16, bLdsVar, bOff);
                matB[nt] = allocId();
                emitOp(funcBody, OpCooperativeMatrixLoadKHR, {tMatB, matB[nt], bPtr, cColMajor, bStrId});
            }
            // Multiply-Accumulate
            for (uint32_t mt = 0; mt < acc.mTiles; ++mt) {
                for (uint32_t nt = 0; nt < acc.nTiles; ++nt) {
                    uint32_t res = allocId();
                    emitOp(funcBody, OpCooperativeMatrixMulAddKHR, {tMatC, res, matA[mt], matB[nt], acc.id[mt][nt]});
                    acc.id[mt][nt] = res;
                }
            }
        }

        // Store 16x16 FP32 Acc16 into sC[256] (ColumnMajor: sC[n * 16 + m]) + barrier
        void storeAccToLdsC(const Acc16& acc) {
            uint32_t cColMajor = cU32(1u);
            uint32_t cStr16    = cU32(16u);
            for (uint32_t mt = 0; mt < acc.mTiles; ++mt) {
                for (uint32_t nt = 0; nt < acc.nTiles; ++nt) {
                    uint32_t off = (nt * tileN) * 16u + (mt * tileM);
                    uint32_t ptr = ptrLdsC(cU32(off));
                    emitOp(funcBody, OpCooperativeMatrixStoreKHR, {ptr, acc.id[mt][nt], cColMajor, cStr16});
                }
            }
            wgBarrier();
        }

        // Emit structured for-loop: for (idx = lid; idx < 256; idx += LOCAL_X) { body(idx, n, m) }
        template <typename BodyFn>
        void emitFor256(uint32_t lid, BodyFn&& body) {
            uint32_t lblPre  = allocId();
            uint32_t lblHdr  = allocId();
            uint32_t lblBody = allocId();
            uint32_t lblCont = allocId();
            uint32_t lblExit = allocId();
            emitOp(funcBody, OpBranch, {lblPre});
            emitOp(funcBody, OpLabel, {lblPre});
            emitOp(funcBody, OpBranch, {lblHdr});

            emitOp(funcBody, OpLabel, {lblHdr});
            uint32_t idxPhi = allocId();
            uint32_t idxNext = allocId();
            emitOp(funcBody, OpPhi, {tU32, idxPhi, lid, lblPre, idxNext, lblCont});
            uint32_t cond = cmpULt(idxPhi, cU32(256u));
            emitOp(funcBody, OpLoopMerge, {lblExit, lblCont, 0u});
            emitOp(funcBody, OpBranchConditional, {cond, lblBody, lblExit});

            emitOp(funcBody, OpLabel, {lblBody});
            uint32_t n = uShr(idxPhi, cU32(4u));
            uint32_t m = uAnd(idxPhi, cU32(15u));
            body(idxPhi, n, m);
            emitOp(funcBody, OpBranch, {lblCont});

            emitOp(funcBody, OpLabel, {lblCont});
            emitOp(funcBody, OpIAdd, {tU32, idxNext, idxPhi, idSpecLocalX});
            emitOp(funcBody, OpBranch, {lblHdr});

            emitOp(funcBody, OpLabel, {lblExit});
        }

        // Copy 16x16 half tile from ScratchHalf (stride=16) into Workgroup LDS array slot
        void copyScratchToLds(uint32_t lid, uint32_t scrHalfBase, uint32_t dstLdsVar, uint32_t dstSlot) {
            emitFor256(lid, [&](uint32_t idx, uint32_t /*n*/, uint32_t /*m*/) {
                uint32_t v = load(tF16, ptrScrHalf(uAdd(scrHalfBase, idx)));
                uint32_t dstIdx = (dstSlot == 0u) ? idx : uAdd(cU32(dstSlot * 256u), idx);
                store(ac1(pWgF16, dstLdsVar, dstIdx), v);
            });
        }

        // Post-op: read sC[idx] + bias[m], optional residual, optional ReLU, optional OOB mask, write to LDS or ScratchHalf
        enum PostAct { ACT_NONE = 0, ACT_RELU = 1, ACT_LRELU02 = 2 };
        enum ResSrc  { RES_NONE = 0, RES_LDS_VAR = 1, RES_SCRATCH_HALF = 2 };

        void emitPostToLds(uint32_t lid, uint32_t biasByteOff, PostAct act,
                           ResSrc resSrc, uint32_t resVarOrScrBase, uint32_t resSlotOrStride,
                           uint32_t dstLdsVar, uint32_t dstSlot) {
            uint32_t biasFloatIdx = cU32(biasByteOff >> 2u);
            emitFor256(lid, [&](uint32_t idx, uint32_t n, uint32_t m) {
                uint32_t v = load(tF32, ptrLdsC(idx));
                uint32_t b = load(tF32, ptrInitFloat(uAdd(biasFloatIdx, m)));
                v = fAdd(v, b);
                if (resSrc == RES_LDS_VAR) {
                    uint32_t rIdx = (resSlotOrStride == 0u) ? idx : uAdd(cU32(resSlotOrStride * 256u), idx);
                    v = fAdd(v, f16To32(load(tF16, ac1(pWgF16, resVarOrScrBase, rIdx))));
                } else if (resSrc == RES_SCRATCH_HALF) {
                    uint32_t sOff = (resSlotOrStride == 16u) ? idx : uAdd(uMul(n, cU32(resSlotOrStride)), m);
                    v = fAdd(v, f16To32(load(tF16, ptrScrHalf(uAdd(resVarOrScrBase, sOff)))));
                }
                if (act == ACT_RELU) {
                    v = fMax(v, cF32(0.0f));
                } else if (act == ACT_LRELU02) {
                    v = sel(tF32, cmpFGt(v, cF32(0.0f)), v, fMul(v, cF32(0.2f)));
                }
                uint32_t h = f32To16(v);
                uint32_t dstIdx = (dstSlot == 0u) ? idx : uAdd(cU32(dstSlot * 256u), idx);
                store(ac1(pWgF16, dstLdsVar, dstIdx), h);
            });
            wgBarrier();
        }

        // Post-op directly to ScratchHalf with OOB zeroing (pixel x = pxBase + n * pxStep)
        void emitPostToScratch(uint32_t lid, uint32_t biasByteOff, PostAct act,
                               ResSrc resSrc, uint32_t resVarOrScrBase, uint32_t resSlotOrStride,
                               uint32_t dstScrHalfBase, uint32_t dstStrideElems,
                               uint32_t pxBase, uint32_t pxStepShift, uint32_t pxOrMask,
                               uint32_t pyVal, uint32_t tszX, uint32_t tszY) {
            uint32_t biasFloatIdx = cU32(biasByteOff >> 2u);
            uint32_t oobY = cmpUGe(pyVal, tszY);
            emitFor256(lid, [&](uint32_t idx, uint32_t n, uint32_t m) {
                uint32_t v = load(tF32, ptrLdsC(idx));
                uint32_t b = load(tF32, ptrInitFloat(uAdd(biasFloatIdx, m)));
                v = fAdd(v, b);
                if (resSrc == RES_LDS_VAR) {
                    uint32_t rIdx = (resSlotOrStride == 0u) ? idx : uAdd(cU32(resSlotOrStride * 256u), idx);
                    v = fAdd(v, f16To32(load(tF16, ac1(pWgF16, resVarOrScrBase, rIdx))));
                } else if (resSrc == RES_SCRATCH_HALF) {
                    uint32_t sOff = (resSlotOrStride == 16u) ? idx : uAdd(uMul(n, cU32(resSlotOrStride)), m);
                    v = fAdd(v, f16To32(load(tF16, ptrScrHalf(uAdd(resVarOrScrBase, sOff)))));
                }
                if (act == ACT_RELU) {
                    v = fMax(v, cF32(0.0f));
                } else if (act == ACT_LRELU02) {
                    v = sel(tF32, cmpFGt(v, cF32(0.0f)), v, fMul(v, cF32(0.2f)));
                }
                uint32_t nShift = (pxStepShift == 0u) ? n : uShl(n, cU32(pxStepShift));
                uint32_t px = uAdd(pxBase, nShift);
                if (pxOrMask != 0u) px = uOr(px, cU32(pxOrMask));
                uint32_t oob = bOr(cmpUGe(px, tszX), oobY);
                v = sel(tF32, oob, cF32(0.0f), v);
                uint32_t h = f32To16(v);
                uint32_t dOff = (dstStrideElems == 16u) ? idx : uAdd(uMul(n, cU32(dstStrideElems)), m);
                store(ptrScrHalf(uAdd(dstScrHalfBase, dOff)), h);
            });
            wgBarrier();
        }

        // Dynamic bias base (for pass186 where gz selects bias offset)
        void emitPostToScratchDynBias(uint32_t lid, uint32_t biasFloatIdxId,
                                      uint32_t dstScrHalfBase, uint32_t dstStrideElems,
                                      uint32_t pxBase, uint32_t pxStepShift, uint32_t pxOrMask,
                                      uint32_t pyVal, uint32_t tszX, uint32_t tszY) {
            uint32_t oobY = cmpUGe(pyVal, tszY);
            emitFor256(lid, [&](uint32_t idx, uint32_t n, uint32_t m) {
                uint32_t v = load(tF32, ptrLdsC(idx));
                uint32_t b = load(tF32, ptrInitFloat(uAdd(biasFloatIdxId, m)));
                v = fAdd(v, b);
                uint32_t nShift = (pxStepShift == 0u) ? n : uShl(n, cU32(pxStepShift));
                uint32_t px = uAdd(pxBase, nShift);
                if (pxOrMask != 0u) px = uOr(px, cU32(pxOrMask));
                uint32_t oob = bOr(cmpUGe(px, tszX), oobY);
                v = sel(tF32, oob, cF32(0.0f), v);
                uint32_t h = f32To16(v);
                uint32_t dOff = (dstStrideElems == 16u) ? idx : uAdd(uMul(n, cU32(dstStrideElems)), m);
                store(ptrScrHalf(uAdd(dstScrHalfBase, dOff)), h);
            });
            wgBarrier();
        }

        std::vector<uint32_t> finalize() const {
            std::vector<uint32_t> out;
            out.reserve(5 + caps.size() + exts.size() + imports.size() + memModel.size() +
                        entryPts.size() + execModes.size() + decors.size() + typesConsts.size() + funcBody.size());
            out.push_back(MAGIC);
            out.push_back(VERSION);
            out.push_back(0u);
            out.push_back(nextId);
            out.push_back(0u);
            auto cat = [&](const std::vector<uint32_t>& v) { out.insert(out.end(), v.begin(), v.end()); };
            cat(caps); cat(exts); cat(imports); cat(memModel); cat(entryPts);
            cat(execModes); cat(decors); cat(typesConsts); cat(funcBody);
            return out;
        }
    };
} // namespace spv

// ============================================================================
// Pass Generators (156..186 — 100% Bit-Matched Offsets & Strides)
// ============================================================================
struct TileCfg { int id; uint32_t M, N, K; };
static const TileCfg kTiles[3] = {
    { 0,  8, 16, 16 }, // TILE_8x16x16
    { 1,  8,  8, 16 }, // TILE_8x8x16
    { 2, 16, 16, 16 }, // TILE_16x16x16
};

// pass156: Stride-2 2x2 Conv (32ch normal FP16 -> 48ch ScrFp16), 2 X-tiles per WG, 3 OC planes
static std::vector<uint32_t> genPass156(const TileCfg& tc) {
    spv::Builder b;
    b.initCommon(true, tc.M, tc.N, tc.K, 0, 0, false);
    b.beginMain();

    uint32_t wg  = b.load(b.tV3U32, b.vWgId);
    uint32_t gx  = b.extract(b.tU32, wg, 0u);
    uint32_t gy  = b.extract(b.tU32, wg, 1u);
    uint32_t lid = b.load(b.tU32, b.vLocIdx);
    uint32_t tszX = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(0u)));
    uint32_t tszY = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(1u)));

    uint32_t y0 = b.uOr(b.uShl(gy, b.cU32(1u)), b.cU32(1u));
    uint32_t y1 = b.uAdd(y0, b.cU32(1u));
    uint32_t x0 = b.uOr(b.uShl(gx, b.cU32(11u)), b.cU32(32u));
    uint32_t rByte[2] = {
        b.uAdd(b.uMul(b.cU32(30784u), y0), x0),
        b.uAdd(b.uMul(b.cU32(30784u), y1), x0),
    };
    uint32_t outBaseRow = b.uAdd(b.uMul(b.cU32(7712u), b.uAdd(gy, b.cU32(1u))),
                                 b.uOr(b.uShl(gx, b.cU32(9u)), b.cU32(16u)));
    const uint32_t plB[2] = { 25027392u, 41712320u };

    for (uint32_t oc = 0; oc < 3u; ++oc) {
        uint32_t wOcBase = 10373120u + oc * 4096u;
        for (uint32_t tx = 0; tx < 2u; ++tx) {
            auto acc = b.zeroAcc16();
            for (uint32_t dy = 0; dy < 2u; ++dy) {
                for (uint32_t dx = 0; dx < 2u; ++dx) {
                    uint32_t tap = dy * 2u + dx;
                    for (uint32_t ic = 0; ic < 2u; ++ic) {
                        uint32_t sByte = plB[ic] + dx * 32u + tx * 1024u;
                        uint32_t bHalf = b.uShr(b.uAdd(rByte[dy], b.cU32(sByte)), b.cU32(1u));
                        uint32_t wHalf = (wOcBase + ic * 2048u + tap * 512u) >> 1u;
                        b.mma16(acc, b.cU32(wHalf), 16u, 0u, bHalf, 32u /*64B stride*/);
                    }
                }
            }
            b.storeAccToLdsC(acc);
            uint32_t outOrig = b.uAdd(outBaseRow, b.cU32(oc * 2097664u + tx * 256u));
            uint32_t outHalf = b.scrFp16HalfIdx(outOrig);
            uint32_t pxBase  = b.uAdd(b.uShl(gx, b.cU32(5u)), b.cU32(tx * 16u));
            b.emitPostToScratch(lid, 10385408u + oc * 64u, spv::Builder::ACT_NONE,
                                spv::Builder::RES_NONE, 0u, 0u,
                                outHalf, 16u, pxBase, 0u, 0u, gy, tszX, tszY);
        }
    }
    b.endMain();
    return b.finalize();
}

// pass166: Stride-2 2x2 Conv (48ch ScrFp16 -> 64ch ScrFp16), 2 X-tiles per WG, 4 OC planes
static std::vector<uint32_t> genPass166(const TileCfg& tc) {
    spv::Builder b;
    b.initCommon(true, tc.M, tc.N, tc.K, 0, 0, false);
    b.beginMain();

    uint32_t wg  = b.load(b.tV3U32, b.vWgId);
    uint32_t gx  = b.extract(b.tU32, wg, 0u);
    uint32_t gy  = b.extract(b.tU32, wg, 1u);
    uint32_t lid = b.load(b.tU32, b.vLocIdx);
    uint32_t tszX = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(0u)));
    uint32_t tszY = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(1u)));

    uint32_t y0 = b.uOr(b.uShl(gy, b.cU32(1u)), b.cU32(1u));
    uint32_t y1 = b.uAdd(y0, b.cU32(1u));
    uint32_t x0 = b.uOr(b.uShl(gx, b.cU32(10u)), b.cU32(16u));
    uint32_t rOrig[2] = {
        b.uAdd(b.uMul(b.cU32(7712u), y0), x0),
        b.uAdd(b.uMul(b.cU32(7712u), y1), x0),
    };
    uint32_t outBaseRow = b.uAdd(b.uAdd(b.cU32(6292992u), b.uMul(b.cU32(4128u), b.uAdd(gy, b.cU32(1u)))),
                                 b.uOr(b.uShl(gx, b.cU32(9u)), b.cU32(16u)));

    for (uint32_t oc = 0; oc < 4u; ++oc) {
        uint32_t wOcBase = initFp16Off(10434816u) + oc * 6144u;
        for (uint32_t tx = 0; tx < 2u; ++tx) {
            auto acc = b.zeroAcc16();
            for (uint32_t dy = 0; dy < 2u; ++dy) {
                for (uint32_t dx = 0; dx < 2u; ++dx) {
                    uint32_t tap = dy * 2u + dx;
                    for (uint32_t ic = 0; ic < 3u; ++ic) {
                        uint32_t sOrig = ic * 2097664u + dx * 16u + tx * 512u;
                        uint32_t bHalf = b.scrFp16HalfIdx(b.uAdd(rOrig[dy], b.cU32(sOrig)));
                        uint32_t wHalf = (wOcBase + 2u * (ic * 1024u + tap * 256u)) >> 1u;
                        b.mma16(acc, b.cU32(wHalf), 16u, 0u, bHalf, 32u /*64B stride*/);
                    }
                }
            }
            b.storeAccToLdsC(acc);
            uint32_t outOrig = b.uAdd(outBaseRow, b.cU32(oc * 565536u + tx * 256u));
            uint32_t outHalf = b.scrFp16HalfIdx(outOrig);
            uint32_t pxBase  = b.uAdd(b.uShl(gx, b.cU32(5u)), b.cU32(tx * 16u));
            b.emitPostToScratch(lid, 10447104u + oc * 64u, spv::Builder::ACT_NONE,
                                spv::Builder::RES_NONE, 0u, 0u,
                                outHalf, 16u, pxBase, 0u, 0u, gy, tszX, tszY);
        }
    }
    b.endMain();
    return b.finalize();
}

// FasterNet 48->96->48 (passes 158, 160, 162, 164, 178, 180, 182, 184)
static std::vector<uint32_t> genFasterNet48(const TileCfg& tc, uint32_t W0, uint32_t inBase, uint32_t outBase) {
    spv::Builder b;
    b.initCommon(true, tc.M, tc.N, tc.K, 3u /*sY[3]*/, 6u /*sH[6]*/, true /*sX0*/);
    b.beginMain();

    uint32_t wg  = b.load(b.tV3U32, b.vWgId);
    uint32_t gx  = b.extract(b.tU32, wg, 0u);
    uint32_t gy  = b.extract(b.tU32, wg, 1u);
    uint32_t lid = b.load(b.tU32, b.vLocIdx);
    uint32_t tszX = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(0u)));
    uint32_t tszY = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(1u)));

    uint32_t row0      = b.uAdd(b.uMul(b.cU32(7712u), gy), b.uShl(gx, b.cU32(8u)));
    uint32_t centerOff = b.uAdd(row0, b.cU32(7712u + 16u));
    uint32_t inCenter  = (inBase == 0u) ? centerOff : b.uAdd(centerOff, b.cU32(inBase));

    // Stage 1: 3x3 partial conv (ch 0..15) -> sY[0]; copy sX0, sY[1], sY[2]
    {
        auto acc = b.zeroAcc16();
        for (uint32_t dy = 0; dy < 3u; ++dy) {
            uint32_t r = b.uAdd(row0, b.cU32(dy * 7712u + inBase));
            uint32_t wRow = initFp16Off(W0) + dy * 1536u;
            for (uint32_t dx = 0; dx < 3u; ++dx) {
                uint32_t bHalf = b.scrFp16HalfIdx(b.uAdd(r, b.cU32(dx * 16u)));
                uint32_t wHalf = (wRow + dx * 512u) >> 1u;
                b.mma16(acc, b.cU32(wHalf), 16u, 0u, bHalf, 16u);
            }
        }
        b.storeAccToLdsC(acc);
        b.emitPostToLds(lid, W0 + 2304u, spv::Builder::ACT_NONE, spv::Builder::RES_NONE, 0u, 0u, b.vLdsY, 0u);
    }
    b.copyScratchToLds(lid, b.scrFp16HalfIdx(inCenter), b.vLdsX0, 0u);
    b.copyScratchToLds(lid, b.scrFp16HalfIdx(b.uAdd(inCenter, b.cU32(2097664u))), b.vLdsY, 1u);
    b.copyScratchToLds(lid, b.scrFp16HalfIdx(b.uAdd(inCenter, b.cU32(4195328u))), b.vLdsY, 2u);
    b.wgBarrier();

    // Stage 2: PW1 (48->96) + ReLU -> sH[0..5]
    for (uint32_t oc = 0; oc < 6u; ++oc) {
        auto acc = b.zeroAcc16();
        uint32_t wOc = initFp16Off(W0 + 2432u) + oc * 1536u;
        for (uint32_t ic = 0; ic < 3u; ++ic) {
            uint32_t wHalf = (wOc + ic * 512u) >> 1u;
            b.mma16(acc, b.cU32(wHalf), 16u, b.vLdsY, b.cU32(ic * 256u), 16u);
        }
        b.storeAccToLdsC(acc);
        b.emitPostToLds(lid, W0 + 7040u + oc * 64u, spv::Builder::ACT_RELU, spv::Builder::RES_NONE, 0u, 0u, b.vLdsH, oc);
    }

    // Stage 3: PW2 (96->48) + residual + OOB zero -> ScratchHalf
    uint32_t pxBase = b.uShl(gx, b.cU32(4u));
    for (uint32_t pl = 0; pl < 3u; ++pl) {
        auto acc = b.zeroAcc16();
        uint32_t wPl = initFp16Off(W0 + 7424u) + pl * 3072u;
        for (uint32_t oc = 0; oc < 6u; ++oc) {
            uint32_t wHalf = (wPl + oc * 512u) >> 1u;
            b.mma16(acc, b.cU32(wHalf), 16u, b.vLdsH, b.cU32(oc * 256u), 16u);
        }
        b.storeAccToLdsC(acc);
        uint32_t dstHalf = b.scrFp16HalfIdx(b.uAdd(centerOff, b.cU32(outBase + pl * 2097664u)));
        uint32_t resVar  = (pl == 0u) ? b.vLdsX0 : b.vLdsY;
        uint32_t resSlot = (pl == 0u) ? 0u : pl;
        b.emitPostToScratch(lid, W0 + 12032u + pl * 64u, spv::Builder::ACT_NONE,
                            spv::Builder::RES_LDS_VAR, resVar, resSlot,
                            dstHalf, 16u, pxBase, 0u, 0u, gy, tszX, tszY);
    }
    b.endMain();
    return b.finalize();
}

// FasterNet 64->128->64 (passes 168, 170, 172, 174) AND fused +2x2 Upsample (pass 176)
static std::vector<uint32_t> genFasterNet64(const TileCfg& tc, uint32_t W0, uint32_t inBase, uint32_t outBase, bool isPass176) {
    spv::Builder b;
    b.initCommon(true, tc.M, tc.N, tc.K, 4u /*sY[4]*/, 8u /*sH[8]*/, false);
    b.beginMain();

    uint32_t wg  = b.load(b.tV3U32, b.vWgId);
    uint32_t gx  = b.extract(b.tU32, wg, 0u);
    uint32_t gy  = b.extract(b.tU32, wg, 1u);
    uint32_t lid = b.load(b.tU32, b.vLocIdx);
    uint32_t tszX = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(0u)));
    uint32_t tszY = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(1u)));

    uint32_t row0      = b.uAdd(b.uMul(b.cU32(4128u), gy), b.uShl(gx, b.cU32(8u)));
    uint32_t centerOff = b.uAdd(row0, b.cU32(4128u + 16u));
    uint32_t inCenter  = b.uAdd(centerOff, b.cU32(inBase));

    // Stage 1: 3x3 partial conv (32->32: ocIdx=0..1, icIdx=0..1) -> sY[0..1]; copy sY[2..3]
    for (uint32_t ocIdx = 0; ocIdx < 2u; ++ocIdx) {
        auto acc = b.zeroAcc16();
        for (uint32_t icIdx = 0; icIdx < 2u; ++icIdx) {
            uint32_t wZ = initFp16Off(W0) + (ocIdx * 2u + icIdx) * 4608u;
            uint32_t inPl = inBase + icIdx * 565536u;
            for (uint32_t dy = 0; dy < 3u; ++dy) {
                uint32_t r = b.uAdd(row0, b.cU32(dy * 4128u + inPl));
                uint32_t wRow = wZ + dy * 1536u;
                for (uint32_t dx = 0; dx < 3u; ++dx) {
                    uint32_t bHalf = b.scrFp16HalfIdx(b.uAdd(r, b.cU32(dx * 16u)));
                    uint32_t wHalf = (wRow + dx * 512u) >> 1u;
                    b.mma16(acc, b.cU32(wHalf), 16u, 0u, bHalf, 16u);
                }
            }
        }
        b.storeAccToLdsC(acc);
        b.emitPostToLds(lid, W0 + 9216u + ocIdx * 64u, spv::Builder::ACT_NONE, spv::Builder::RES_NONE, 0u, 0u, b.vLdsY, ocIdx);
    }
    b.copyScratchToLds(lid, b.scrFp16HalfIdx(b.uAdd(inCenter, b.cU32(2u * 565536u))), b.vLdsY, 2u);
    b.copyScratchToLds(lid, b.scrFp16HalfIdx(b.uAdd(inCenter, b.cU32(3u * 565536u))), b.vLdsY, 3u);
    b.wgBarrier();

    // Stage 2: PW1 (64->128) + ReLU -> sH[0..7]
    for (uint32_t oc = 0; oc < 8u; ++oc) {
        auto acc = b.zeroAcc16();
        uint32_t wOc = initFp16Off(W0 + 9344u) + oc * 2048u;
        for (uint32_t ic = 0; ic < 4u; ++ic) {
            uint32_t wHalf = (wOc + ic * 512u) >> 1u;
            b.mma16(acc, b.cU32(wHalf), 16u, b.vLdsY, b.cU32(ic * 256u), 16u);
        }
        b.storeAccToLdsC(acc);
        b.emitPostToLds(lid, W0 + 17536u + oc * 64u, spv::Builder::ACT_RELU, spv::Builder::RES_NONE, 0u, 0u, b.vLdsH, oc);
    }

    // Stage 3: PW2 (128->64) + residual from inCenter
    uint32_t pxBase = b.uShl(gx, b.cU32(4u));
    for (uint32_t pl = 0; pl < 4u; ++pl) {
        auto acc = b.zeroAcc16();
        uint32_t wPl = initFp16Off(W0 + 18048u) + pl * 4096u;
        for (uint32_t oc = 0; oc < 8u; ++oc) {
            uint32_t wHalf = (wPl + oc * 512u) >> 1u;
            b.mma16(acc, b.cU32(wHalf), 16u, b.vLdsH, b.cU32(oc * 256u), 16u);
        }
        b.storeAccToLdsC(acc);
        uint32_t resScrHalf = b.scrFp16HalfIdx(b.uAdd(inCenter, b.cU32(pl * 565536u)));
        if (isPass176) {
            // Keep in sY[pl] for Stage 4 2x2 upsample!
            b.emitPostToLds(lid, W0 + 26240u + pl * 64u, spv::Builder::ACT_NONE,
                            spv::Builder::RES_SCRATCH_HALF, resScrHalf, 16u, b.vLdsY, pl);
        } else {
            uint32_t dstHalf = b.scrFp16HalfIdx(b.uAdd(centerOff, b.cU32(outBase + pl * 565536u)));
            b.emitPostToScratch(lid, W0 + 26240u + pl * 64u, spv::Builder::ACT_NONE,
                                spv::Builder::RES_SCRATCH_HALF, resScrHalf, 16u,
                                dstHalf, 16u, pxBase, 0u, 0u, gy, tszX, tszY);
        }
    }

    // Stage 4 (pass176 only): 2x2 Upsample (64->48) + skip-add from ScrFp16(0..) -> ScrFp16(8555136..)
    if (isPass176) {
        uint32_t uxBase = b.uShl(gx, b.cU32(5u));
        uint32_t uyBase = b.uShl(gy, b.cU32(1u));
        uint32_t xOffUp = b.uOr(b.uShl(gx, b.cU32(9u)), b.cU32(16u));
        for (uint32_t sub = 0; sub < 4u; ++sub) {
            uint32_t sx = sub >> 1u;
            uint32_t sy = sub & 1u;
            uint32_t pySub = (sy == 0u) ? uyBase : b.uAdd(uyBase, b.cU32(1u));
            uint32_t rSub  = b.uAdd(b.uMul(b.cU32(7712u), b.uAdd(pySub, b.cU32(1u))),
                                    b.uAdd(xOffUp, b.cU32(sx * 16u)));
            uint32_t wSub = sy * 12288u + sx * 6144u;
            for (uint32_t pl = 0; pl < 3u; ++pl) {
                auto acc = b.zeroAcc16();
                uint32_t wPl = initFp16Off(10579840u) + pl * 2048u + wSub;
                for (uint32_t ic = 0; ic < 4u; ++ic) {
                    uint32_t wHalf = (wPl + ic * 32u) >> 1u;
                    b.mma16(acc, b.cU32(wHalf), 64u /*128B stride*/, b.vLdsY, b.cU32(ic * 256u), 16u);
                }
                b.storeAccToLdsC(acc);
                uint32_t plOff    = pl * 2097664u;
                uint32_t skipHalf = b.scrFp16HalfIdx(b.uAdd(rSub, b.cU32(plOff)));
                uint32_t dstHalf  = b.scrFp16HalfIdx(b.uAdd(rSub, b.cU32(plOff + 8555136u)));
                b.emitPostToScratch(lid, 10592128u + pl * 64u, spv::Builder::ACT_NONE,
                                    spv::Builder::RES_SCRATCH_HALF, skipHalf, 32u /*64B stride*/,
                                    dstHalf, 32u /*64B stride*/, uxBase, 1u /*n<<1*/, sx, pySub, tszX, tszY);
            }
        }
    }
    b.endMain();
    return b.finalize();
}

// pass186: 2x2 Upsample (48ch ScrFp16 -> 32ch normal ScratchBuffer), gz in {0, 1}
static std::vector<uint32_t> genPass186(const TileCfg& tc) {
    spv::Builder b;
    b.initCommon(true, tc.M, tc.N, tc.K, 0, 0, false);
    b.beginMain();

    uint32_t wg  = b.load(b.tV3U32, b.vWgId);
    uint32_t gx  = b.extract(b.tU32, wg, 0u);
    uint32_t gy  = b.extract(b.tU32, wg, 1u);
    uint32_t gz  = b.extract(b.tU32, wg, 2u);
    uint32_t lid = b.load(b.tU32, b.vLocIdx);
    uint32_t tszX = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(0u)));
    uint32_t tszY = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(1u)));

    uint32_t inOff = b.uAdd(b.uAdd(b.uMul(b.cU32(7712u), b.uAdd(gy, b.cU32(1u))),
                                   b.uOr(b.uShl(gx, b.cU32(8u)), b.cU32(16u))),
                            b.cU32(6292992u));
    uint32_t biasFloatIdx = b.uAdd(b.cU32(10647680u >> 2u), b.uShl(gz, b.cU32(4u))); // gz * 16 floats
    uint32_t wGzHalf = b.uAdd(b.cU32(initFp16Off(10641536u) >> 1u), b.uMul(gz, b.cU32(3072u))); // gz * 6144B / 2
    uint32_t outGzByte = b.uAdd(b.cU32(12585984u), b.uMul(gz, b.cU32(16684928u)));
    uint32_t xOutBase = b.uOr(b.uShl(gx, b.cU32(10u)), b.cU32(32u));
    uint32_t uxBase = b.uShl(gx, b.cU32(5u));
    uint32_t uyBase = b.uShl(gy, b.cU32(1u));

    static const uint32_t kWSubBytes[4] = { 0u, 1024u, 512u, 1536u };
    for (uint32_t sub = 0; sub < 4u; ++sub) {
        uint32_t sx = sub >> 1u;
        uint32_t sy = sub & 1u;
        auto acc = b.zeroAcc16();
        uint32_t wSubHalf = b.uAdd(wGzHalf, b.cU32(kWSubBytes[sub] >> 1u));
        for (uint32_t ic = 0; ic < 3u; ++ic) {
            uint32_t bHalf = b.scrFp16HalfIdx(b.uAdd(inOff, b.cU32(ic * 2097664u)));
            uint32_t wHalf = (ic == 0u) ? wSubHalf : b.uAdd(wSubHalf, b.cU32(ic * 1024u)); // 2048B / 2
            b.mma16(acc, wHalf, 16u, 0u, bHalf, 16u);
        }
        b.storeAccToLdsC(acc);
        uint32_t pySub = (sy == 0u) ? uyBase : b.uAdd(uyBase, b.cU32(1u));
        uint32_t outByte = b.uAdd(outGzByte,
                           b.uAdd(b.uMul(b.cU32(30784u), b.uAdd(pySub, b.cU32(1u))),
                                  b.uAdd(xOutBase, b.cU32(sx * 32u))));
        uint32_t outHalf = b.uShr(outByte, b.cU32(1u));
        b.emitPostToScratchDynBias(lid, biasFloatIdx, outHalf, 32u /*64B stride*/,
                                   uxBase, 1u, sx, pySub, tszX, tszY);
    }
    b.endMain();
    return b.finalize();
}

// Tile-agnostic 1D border-zeroing odd passes (157, 159, ..., 185) on ScrFp16 shadow region
struct OddBorderPass {
    int passId;
    uint32_t maxW, maxH, rowStride, baseOff, nPlanes, planeStride;
};
static const OddBorderPass kOddPasses[15] = {
    { 157, 481u, 271u, 7712u,       0u, 3u, 2097664u },
    { 159, 481u, 271u, 7712u, 6292992u, 3u, 2097664u },
    { 161, 481u, 271u, 7712u,       0u, 3u, 2097664u },
    { 163, 481u, 271u, 7712u, 6292992u, 3u, 2097664u },
    { 165, 481u, 271u, 7712u,       0u, 3u, 2097664u },
    { 167, 257u, 136u, 4128u, 6292992u, 4u,  565536u },
    { 169, 257u, 136u, 4128u, 8555136u, 4u,  565536u },
    { 171, 257u, 136u, 4128u, 6292992u, 4u,  565536u },
    { 173, 257u, 136u, 4128u, 8555136u, 4u,  565536u },
    { 175, 257u, 136u, 4128u, 6292992u, 4u,  565536u },
    { 177, 481u, 271u, 7712u, 8555136u, 3u, 2097664u },
    { 179, 481u, 271u, 7712u,       0u, 3u, 2097664u },
    { 181, 481u, 271u, 7712u, 6292992u, 3u, 2097664u },
    { 183, 481u, 271u, 7712u,       0u, 3u, 2097664u },
    { 185, 481u, 271u, 7712u, 6292992u, 3u, 2097664u },
};

static std::vector<uint32_t> genOddBorder(const OddBorderPass& p) {
    spv::Builder b;
    b.initCommon(false, 16, 16, 16, 0, 0, false);
    b.beginMain(true /*fixed LocalSize 32,1,1*/);

    uint32_t gid = b.load(b.tV3U32, b.vGlobId);
    uint32_t tid = b.extract(b.tU32, gid, 0u);
    uint32_t W   = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(0u)));
    uint32_t H   = b.load(b.tU32, b.ac1(b.pPcU32, b.vPc, b.cU32(1u)));

    uint32_t remW = b.sel(b.tU32, b.cmpULt(W, b.cU32(p.maxW)), b.uSub(b.cU32(p.maxW), W), b.cU32(0u));
    uint32_t remH = b.sel(b.tU32, b.cmpULt(H, b.cU32(p.maxH)), b.uSub(b.cU32(p.maxH), H), b.cU32(0u));
    uint32_t padR = b.uMin(remW, b.cU32(33u));
    uint32_t padB = b.uMin(remH, b.cU32(1u));

    uint32_t wPlus1 = b.uAdd(W, b.cU32(1u));
    uint32_t topW   = b.uAdd(wPlus1, padR);
    uint32_t nRight = b.uMul(H, padR);
    uint32_t nBot   = b.uMul(topW, padB);
    uint32_t s1     = b.uAdd(topW, H);
    uint32_t s2     = b.uAdd(s1, nRight);
    uint32_t total  = b.uAdd(s2, nBot);

    uint32_t inRange = b.cmpULt(tid, total);
    uint32_t lblDo   = b.allocId();
    uint32_t lblEnd  = b.allocId();
    spv::Builder::emitOp(b.funcBody, spv::OpSelectionMerge, {lblEnd, 0u});
    spv::Builder::emitOp(b.funcBody, spv::OpBranchConditional, {inRange, lblDo, lblEnd});

    spv::Builder::emitOp(b.funcBody, spv::OpLabel, {lblDo});
    // Safe non-zero divisors for branchless select
    uint32_t safePadR = b.sel(b.tU32, b.cmpEq(padR, b.cU32(0u)), b.cU32(1u), padR);
    uint32_t safeTopW = b.sel(b.tU32, b.cmpEq(topW, b.cU32(0u)), b.cU32(1u), topW);

    uint32_t isTop   = b.cmpULt(tid, topW);
    uint32_t isLeft  = b.cmpULt(tid, s1);
    uint32_t isRight = b.cmpULt(tid, s2);

    uint32_t kLeft  = b.uSub(tid, topW);
    uint32_t kRight = b.uSub(tid, s1);
    uint32_t kBot   = b.uSub(tid, s2);

    uint32_t xRight = b.uAdd(wPlus1, b.uMod(kRight, safePadR));
    uint32_t yRight = b.uAdd(b.uDiv(kRight, safePadR), b.cU32(1u));
    uint32_t xBot   = b.uMod(kBot, safeTopW);
    uint32_t yBot   = b.uAdd(b.uAdd(H, b.cU32(1u)), b.uDiv(kBot, safeTopW));

    uint32_t x = b.sel(b.tU32, isTop, tid,
                 b.sel(b.tU32, isLeft, b.cU32(0u),
                 b.sel(b.tU32, isRight, xRight, xBot)));
    uint32_t y = b.sel(b.tU32, isTop, b.cU32(0u),
                 b.sel(b.tU32, isLeft, b.uAdd(kLeft, b.cU32(1u)),
                 b.sel(b.tU32, isRight, yRight, yBot)));

    uint32_t origOff = b.uAdd(b.uMul(b.cU32(p.rowStride), y), b.uShl(x, b.cU32(4u)));
    if (p.baseOff != 0u) origOff = b.uAdd(origOff, b.cU32(p.baseOff));
    // fp16ByteOff = 58397248 + (origOff << 1) -> uint32 index = (58397248 >> 2) + (origOff >> 1)
    uint32_t baseU32 = b.uAdd(b.cU32(SCRATCH_FP16_BASE >> 2u), b.uShr(origOff, b.cU32(1u)));
    uint32_t cZero   = b.cU32(0u);
    for (uint32_t pl = 0; pl < p.nPlanes; ++pl) {
        // Plane byte stride in FP16 shadow = 2 * planeStride -> uint32 stride = planeStride / 2
        uint32_t plU32 = (pl == 0u) ? baseU32 : b.uAdd(baseU32, b.cU32(pl * (p.planeStride >> 1u)));
        for (uint32_t w = 0; w < 8u; ++w) {
            uint32_t idx = (w == 0u) ? plU32 : b.uAdd(plU32, b.cU32(w));
            b.store(b.ptrScrUint(idx), cZero);
        }
    }
    spv::Builder::emitOp(b.funcBody, spv::OpBranch, {lblEnd});
    spv::Builder::emitOp(b.funcBody, spv::OpLabel, {lblEnd});

    b.endMain();
    return b.finalize();
}

static bool writeSpv(const std::string& path, const std::vector<uint32_t>& words) {
    std::ofstream of(path, std::ios::binary);
    if (!of) return false;
    of.write(reinterpret_cast<const char*>(words.data()), (std::streamsize)(words.size() * 4));
    return of.good();
}

struct FnSpec { int passId; uint32_t W0, inBase, outBase; bool is64; };
static const FnSpec kFnSpecs[12] = {
    { 158, 10385664u,       0u, 6292992u, false },
    { 160, 10397952u, 6292992u,       0u, false },
    { 162, 10410240u,       0u, 6292992u, false },
    { 164, 10422528u, 6292992u,       0u, false },
    { 178, 10592384u, 8555136u,       0u, false },
    { 180, 10604672u,       0u, 6292992u, false },
    { 182, 10616960u, 6292992u,       0u, false },
    { 184, 10629248u,       0u, 6292992u, false },
    { 168, 10447360u, 6292992u, 8555136u, true  },
    { 170, 10473856u, 8555136u, 6292992u, true  },
    { 172, 10500352u, 6292992u, 8555136u, true  },
    { 174, 10526848u, 8555136u, 6292992u, true  },
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <out_spv_dir>\n", argv[0]);
        return 1;
    }
    std::string outDir = argv[1];
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('\\');

    int count = 0;
    for (const auto& tc : kTiles) {
        auto emit = [&](int pid, const std::vector<uint32_t>& spvWords) -> bool {
            char fn[64];
            snprintf(fn, sizeof(fn), "xmx_t%d_p%d.spv", tc.id, pid);
            if (!writeSpv(outDir + fn, spvWords)) {
                fprintf(stderr, "Failed to write %s\n", (outDir + fn).c_str());
                return false;
            }
            count++;
            return true;
        };
        if (!emit(156, genPass156(tc))) return 1;
        if (!emit(166, genPass166(tc))) return 1;
        for (const auto& f : kFnSpecs) {
            auto w = f.is64 ? genFasterNet64(tc, f.W0, f.inBase, f.outBase, false)
                            : genFasterNet48(tc, f.W0, f.inBase, f.outBase);
            if (!emit(f.passId, w)) return 1;
        }
        if (!emit(176, genFasterNet64(tc, 10553344u, 6292992u, 0u, true))) return 1;
        if (!emit(186, genPass186(tc))) return 1;
    }

    for (const auto& op : kOddPasses) {
        char fn[64];
        snprintf(fn, sizeof(fn), "xmx_t3_p%d.spv", op.passId);
        if (!writeSpv(outDir + fn, genOddBorder(op))) {
            fprintf(stderr, "Failed to write %s\n", (outDir + fn).c_str());
            return 1;
        }
        count++;
    }

    printf("Generated %d pure SPIR-V 1.6 Intel Arc XMX shaders (3 tiles x 16 coopmat + 15 border) into %s\n",
           count, outDir.c_str());
    return 0;
}
