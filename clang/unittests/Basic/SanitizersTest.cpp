//===- unittests/Basic/SanitizersTest.cpp - Test Sanitizers ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Basic/Sanitizers.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/NoSanitizeList.h"
#include "clang/Basic/SanitizerSpecialCaseList.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"

#include "gmock/gmock-matchers.h"
#include "gtest/gtest.h"

using namespace clang;

using testing::Contains;
using testing::Not;

TEST(SanitizersTest, serializeSanitizers) {
  SanitizerSet Set;
  Set.set(parseSanitizerValue("memory", false), true);
  Set.set(parseSanitizerValue("nullability-arg", false), true);

  SmallVector<StringRef, 4> Serialized;
  serializeSanitizerSet(Set, Serialized);

  ASSERT_EQ(Serialized.size(), 2u);
  ASSERT_THAT(Serialized, Contains("memory"));
  ASSERT_THAT(Serialized, Contains("nullability-arg"));
}

TEST(SanitizersTest, serializeSanitizersIndividual) {
  SanitizerSet Set;
  Set.set(parseSanitizerValue("memory", false), true);
  Set.set(parseSanitizerValue("nullability-arg", false), true);
  Set.set(parseSanitizerValue("nullability-assign", false), true);
  Set.set(parseSanitizerValue("nullability-return", false), true);

  SmallVector<StringRef, 4> Serialized;
  serializeSanitizerSet(Set, Serialized);

  ASSERT_EQ(Serialized.size(), 4u);
  ASSERT_THAT(Serialized, Contains("memory"));
  ASSERT_THAT(Serialized, Contains("nullability-arg"));
  ASSERT_THAT(Serialized, Contains("nullability-assign"));
  ASSERT_THAT(Serialized, Contains("nullability-return"));
  // Individual sanitizers don't get squashed into a single group.
  ASSERT_THAT(Serialized, Not(Contains("nullability")));
}

TEST(SanitizerSpecialCaseListTest, PrefixMasksAndBlame) {
  auto FS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  FS->addFile("/ignore.txt", 0,
              llvm::MemoryBuffer::getMemBuffer(
                  "[address]\n"
                  "fun:foo\n"
                  "custom:bar\n"
                  "[cfi-vcall]\n"
                  "src:a.cc\n"
                  "[undefined]\n"
                  "mainfile:main.cc\n"
                  "[nonexistent-sanitizer]\n"
                  "fun:ignored\n"));

  std::string Err;
  auto SSCL = SanitizerSpecialCaseList::create({"/ignore.txt"}, *FS, Err);
  ASSERT_TRUE(SSCL) << Err;

  EXPECT_TRUE(
      static_cast<bool>(SSCL->getMaskForPrefix("fun") & SanitizerKind::Address));
  EXPECT_FALSE(
      static_cast<bool>(SSCL->getMaskForPrefix("fun") & SanitizerKind::CFIVCall));
  EXPECT_TRUE(static_cast<bool>(SSCL->getMaskForPrefix("src") &
                                SanitizerKind::CFIVCall));
  EXPECT_FALSE(
      static_cast<bool>(SSCL->getMaskForPrefix("src") & SanitizerKind::Address));
  EXPECT_TRUE(static_cast<bool>(SSCL->getMaskForPrefix("mainfile") &
                                SanitizerKind::Alignment));
  EXPECT_FALSE(static_cast<bool>(SSCL->getMaskForPrefix("mainfile") &
                                 SanitizerKind::Address));
  EXPECT_FALSE(static_cast<bool>(SSCL->getMaskForPrefix("global")));
  EXPECT_FALSE(static_cast<bool>(SSCL->getMaskForPrefix("type")));
  EXPECT_TRUE(static_cast<bool>(SSCL->getMaskForPrefix("custom") &
                                SanitizerKind::Address));

  EXPECT_TRUE(SSCL->inSection(SanitizerKind::Address, "fun", "foo"));
  EXPECT_FALSE(SSCL->inSection(SanitizerKind::CFIVCall, "fun", "foo"));
  EXPECT_TRUE(SSCL->inSection(SanitizerKind::CFIVCall, "src", "a.cc"));
  EXPECT_TRUE(SSCL->inSection(SanitizerKind::Address, "custom", "bar"));
  EXPECT_FALSE(SSCL->inSection(SanitizerMask(), "fun", "foo"));
}

TEST(NoSanitizeListTest, FileIDCacheAndCategories) {
  auto FS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  FS->addFile("/a.cc", 0, llvm::MemoryBuffer::getMemBuffer("int a;\n"));
  FS->addFile("/b.cc", 0, llvm::MemoryBuffer::getMemBuffer("int b;\n"));
  FS->addFile("/ignore.txt", 0,
              llvm::MemoryBuffer::getMemBuffer(
                  "[address]\n"
                  "src:*/a.cc\n"
                  "src:*/b.cc=init\n"
                  "[kernel-address]\n"
                  "src:*/a.cc=sanitize\n"
                  "[alignment]\n"
                  "src:*/b.cc\n"
                  "[cfi-vcall]\n"
                  "src:*/a.cc\n"));

  FileSystemOptions FSO;
  FileManager FM(FSO, FS);
  DiagnosticOptions DiagOpts;
  DiagnosticsEngine Diags(DiagnosticIDs::create(), DiagOpts,
                          new IgnoringDiagConsumer());
  SourceManager SM(Diags, FM);

  auto FEA = FM.getFileRef("/a.cc");
  ASSERT_TRUE(static_cast<bool>(FEA));
  auto FEB = FM.getFileRef("/b.cc");
  ASSERT_TRUE(static_cast<bool>(FEB));

  FileID FIDA = SM.createFileID(*FEA, SourceLocation(), SrcMgr::C_User);
  FileID FIDB = SM.createFileID(*FEB, SourceLocation(), SrcMgr::C_User);
  SourceLocation LocA = SM.getLocForStartOfFile(FIDA);
  SourceLocation LocB = SM.getLocForStartOfFile(FIDB);

  NoSanitizeList NSL({"/ignore.txt"}, SM);

  // Query single bits first, then batch, then single bits again (hits cache).
  EXPECT_TRUE(NSL.containsLocation(SanitizerKind::Address, LocA));
  EXPECT_FALSE(NSL.containsLocation(SanitizerKind::KernelAddress, LocA));
  EXPECT_FALSE(NSL.containsLocation(SanitizerKind::Alignment, LocA));

  SanitizerMask Multi = SanitizerKind::Address | SanitizerKind::KernelAddress |
                        SanitizerKind::Alignment | SanitizerKind::CFIVCall;
  EXPECT_EQ(NSL.getIgnoredMaskForFileID(Multi, FIDA),
            SanitizerKind::Address | SanitizerKind::CFIVCall);
  // Repeat batch query to exercise full cache hit.
  EXPECT_EQ(NSL.getIgnoredMaskForFileID(Multi, FIDA),
            SanitizerKind::Address | SanitizerKind::CFIVCall);
  EXPECT_TRUE(NSL.containsFileID(SanitizerKind::CFIVCall, FIDA));

  // Cross-section =sanitize with multi-bit mask in containsLocation must
  // preserve exact non-cached blame semantics (kernel-address=sanitize appears
  // after address in the file).
  EXPECT_FALSE(NSL.containsLocation(
      SanitizerKind::Address | SanitizerKind::KernelAddress, LocA));

  // Non-empty category ("init") must not be conflated with empty-category cache.
  EXPECT_FALSE(NSL.containsLocation(SanitizerKind::Address, LocB));
  EXPECT_TRUE(NSL.containsLocation(SanitizerKind::Address, LocB, "init"));
  EXPECT_FALSE(NSL.containsLocation(SanitizerKind::Address, LocB));
  EXPECT_EQ(NSL.getIgnoredMaskForFileID(Multi, FIDB), SanitizerKind::Alignment);

  // Invalid location returns false.
  EXPECT_FALSE(NSL.containsLocation(SanitizerKind::Address, SourceLocation()));
}

TEST(NoSanitizeListTest, WildcardSrcMatchesBufferWithoutFileEntry) {
  auto FS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  FS->addFile("/ignore.txt", 0,
              llvm::MemoryBuffer::getMemBuffer("[address]\nsrc:*\n"));

  FileSystemOptions FSO;
  FileManager FM(FSO, FS);
  DiagnosticOptions DiagOpts;
  DiagnosticsEngine Diags(DiagnosticIDs::create(), DiagOpts,
                          new IgnoringDiagConsumer());
  SourceManager SM(Diags, FM);

  FileID MemFID =
      SM.createFileID(llvm::MemoryBuffer::getMemBufferCopy("int x;\n"));
  SourceLocation MemLoc = SM.getLocForStartOfFile(MemFID);

  NoSanitizeList NSL({"/ignore.txt"}, SM);
  EXPECT_TRUE(NSL.containsLocation(SanitizerKind::Address, MemLoc));
  EXPECT_EQ(NSL.getIgnoredMaskForFileID(SanitizerKind::Address, MemFID),
            SanitizerKind::Address);
}
