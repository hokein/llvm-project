//===--- SanitizerSpecialCaseList.cpp - SCL for sanitizers ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// An extension of SpecialCaseList to allowing querying sections by
// SanitizerMask.
//
//===----------------------------------------------------------------------===//
#include "clang/Basic/SanitizerSpecialCaseList.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSwitch.h"

using namespace clang;

unsigned SanitizerSpecialCaseList::getKnownPrefix(StringRef Prefix) {
  return llvm::StringSwitch<unsigned>(Prefix)
      .Case("fun", KP_Fun)
      .Case("src", KP_Src)
      .Case("mainfile", KP_MainFile)
      .Case("global", KP_Global)
      .Case("type", KP_Type)
      .Default(KP_Count);
}

std::unique_ptr<SanitizerSpecialCaseList>
SanitizerSpecialCaseList::create(const std::vector<std::string> &Paths,
                                 llvm::vfs::FileSystem &VFS,
                                 std::string &Error) {
  std::unique_ptr<clang::SanitizerSpecialCaseList> SSCL(
      new SanitizerSpecialCaseList());
  if (SSCL->createInternal(Paths, VFS, Error)) {
    SSCL->createSanitizerSections();
    return SSCL;
  }
  return nullptr;
}

std::unique_ptr<SanitizerSpecialCaseList>
SanitizerSpecialCaseList::createOrDie(const std::vector<std::string> &Paths,
                                      llvm::vfs::FileSystem &VFS) {
  std::string Error;
  if (auto SSCL = create(Paths, VFS, Error))
    return SSCL;
  llvm::report_fatal_error(StringRef(Error));
}

void SanitizerSpecialCaseList::createSanitizerSections() {
  static constexpr StringRef KnownPrefixNames[KP_Count] = {
      "fun", "src", "mainfile", "global", "type"};
  for (const auto &S : sections()) {
    SanitizerMask Mask;

#define SANITIZER(NAME, ID)                                                    \
  if (S.matchName(NAME))                                                       \
    Mask |= SanitizerKind::ID;
#define SANITIZER_GROUP(NAME, ID, ALIAS) SANITIZER(NAME, ID)

#include "clang/Basic/Sanitizers.def"
#undef SANITIZER
#undef SANITIZER_GROUP

    if (!Mask)
      continue;

    uint8_t KnownPrefixes = 0;
    for (unsigned I = 0; I < KP_Count; ++I) {
      if (S.hasPrefix(KnownPrefixNames[I])) {
        KnownPrefixes |= 1u << I;
        PrefixMasks[I] |= Mask;
      }
    }

    SanitizerSections.emplace_back(Mask, S, KnownPrefixes);
  }
}

SanitizerMask
SanitizerSpecialCaseList::getMaskForPrefix(StringRef Prefix) const {
  unsigned KP = getKnownPrefix(Prefix);
  if (KP < KP_Count)
    return PrefixMasks[KP];
  SanitizerMask Mask;
  for (const auto &S : SanitizerSections)
    if (S.S.hasPrefix(Prefix))
      Mask |= S.Mask;
  return Mask;
}

bool SanitizerSpecialCaseList::inSection(SanitizerMask Mask, StringRef Prefix,
                                         StringRef Query,
                                         StringRef Category) const {
  return inSectionBlame(Mask, Prefix, Query, Category) != NotFound;
}

std::pair<unsigned, unsigned>
SanitizerSpecialCaseList::inSectionBlame(SanitizerMask Mask, StringRef Prefix,
                                         StringRef Query,
                                         StringRef Category) const {
  if (!Mask)
    return NotFound;
  uint8_t PrefixBit = 0;
  unsigned KP = getKnownPrefix(Prefix);
  if (KP < KP_Count) {
    if (!(PrefixMasks[KP] & Mask))
      return NotFound;
    PrefixBit = 1u << KP;
  }
  for (const auto &S : llvm::reverse(SanitizerSections)) {
    if ((!PrefixBit || (S.KnownPrefixes & PrefixBit)) && (S.Mask & Mask)) {
      unsigned LineNum = S.S.getLastMatch(Prefix, Query, Category);
      if (LineNum > 0)
        return {S.S.fileIndex(), LineNum};
    }
  }
  return NotFound;
}
