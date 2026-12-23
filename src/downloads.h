// SPDX-License-Identifier: GPL-3.0-only
// Everything the app downloads on first use: fixed versions, checked against these SHA-256 hashes.
#pragma once
#include <windows.h>

struct File { PCWSTR path, url; DWORD size; PCSTR sha256; };

// Models, their licences and the word list.
constexpr File MODEL_FILES[] = {
    {L"models\\honorable_sturgeon\\model_fp32.pte",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/honorable_sturgeon/model_fp32.pte",
     2649856, "725242bab5d14345e96ff214e8de2bfbc1f962c232d320df9c24cb82ffd1fbaf"},
    {L"models\\honorable_sturgeon\\metadata.json",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/honorable_sturgeon/metadata.json",
     2946, "af24e004ca7241aa31d0e97f5730b9e6daf7f388abd2e775bf80a2024b8f071f"},
    {L"models\\magic_macaw\\model_fp32.pte",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/magic_macaw/model_fp32.pte",
     1247468, "01eaf16ac4bc0f1ed0698c240807f0e95e6d427bcf6de04983ffc50736744d85"},
    {L"models\\magic_macaw\\metadata.json",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/magic_macaw/metadata.json",
     1683, "65ffc8890de41782eb3322aa96f31df24463ea434a200d3ce84aad4fe7c28a11"},
    {L"models\\hungry_jellyfish\\context_lm.pte",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/hungry_jellyfish/context_lm.pte",
     6247616, "74d29f56a513c0c60abcd43df3b16a6b68925cdf4e97e51b094a5275ec2810d7"},
    {L"models\\hungry_jellyfish\\metadata.json",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/hungry_jellyfish/metadata.json",
     59, "3daee38ea94796b676e7f60c3e1cf22525d5ae4dbdfa2787979a99e4573d9495"},
    {L"models\\hungry_jellyfish\\vocab.txt",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/hungry_jellyfish/vocab.txt",
     284965, "a7db66376783b5a23ee3d4a2aaa8f2499fd9b35f975e92bcb248664c2cf6ebd1"},
    {L"models\\FUTO-LICENSE.md",
     L"https://huggingface.co/futo-org/futo-swipe/resolve/0a9a44bbe4d5b8aa8d1ff579ffc40d4861ae2467/LICENSE.md",
     5826, "ef6b4f6437efa0a2929de351b10c16a8c870b32e1c23054ac76af61531f5db21"},
    {L"models\\cleverkeys\\ctc_swipe_encoder.onnx",
     L"https://raw.githubusercontent.com/tribixbite/CleverKeys/eb80a51569345102f861b137b86fd2c1023d4b8f/web_demo/ctc_swipe_encoder.onnx",
     3052318, "84718e6ebc8020176f27b9668e50922a765c96838307b640a8db9ab0549e88e5"},
    {L"models\\cleverkeys\\NOTICE.txt",
     L"https://raw.githubusercontent.com/tribixbite/CleverKeys/49dba02368e2b0bcd207dd1517f1f7ed74e937cf/NOTICE",
     26401, "db6b1516294ce8e337fc2562f88d2b84aed7bfb4d05b6a61b6d96a83be95851a"},
    {L"en.combined",
     L"https://codeberg.org/Helium314/aosp-dictionaries/raw/commit/ff0cd52be8d9530200fefe8b296c53d4f662091e/wordlists/main_en_US.combined",
     15196078, "73308519ff089c73baa35e08f25087bb62ed4a6bf2f96af3efb402187f7c9edb"},
};

// What runs CleverKeys' model: ONNX Runtime, and the Microsoft C++ runtime it needs, which not every PC has.
constexpr File RUNTIME_FILES[] = {
    {L"downloads\\onnxruntime.zip",
     L"https://files.pythonhosted.org/packages/a9/3e/27039badc39a1b01628b6b40b1ff1bf4a886e6dfb2f311c483606b7c86f7/onnxruntime-1.32.0-cp312-cp312-win_amd64.whl",
     16698767, "efe7456952c243a05a53d5b8732953625144642c2f3989094277f6217f0c0c40"},
    {L"downloads\\msvc_runtime.zip",
     L"https://files.pythonhosted.org/packages/98/33/be9ef68901200813fc174a06758b4ae48ca4eb58fa783280dd879d5fd048/msvc_runtime-14.51.36231-cp312-cp312-win_amd64.whl",
     2052033, "89f70d1a37bb64164cdb09d02dd82d6b1400e1310be2995b4ed5a9f23efe2222"},
};
