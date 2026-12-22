##
#
#  Lenovo Legion Y700 Gen 5 (TB323FU, baldur), Qualcomm SM8850P (Kaanapali). Based on K1ym wujiPkg / OnePlus infinitiPkg.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

[Defines]
  PLATFORM_NAME                  = baldur
  PLATFORM_GUID                  = 7678320D-B232-4C96-B56E-4932DBA477E1
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/baldurPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = baldurPkg/baldur.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

  #
  # 0 = SM8850 family (TB323FU live: soc_id 661 / 0x295 CANOEP rev 2.0, 8 cores)
  #
  SOC_TYPE                       = 0

!include KaanapaliPkg/KaanapaliPkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory (low bank; the high bank comes from the SMEM RAM partitions at runtime)
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack (xbl_config UEFI_Stack)
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xC6E0D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Lenovo"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Legion Y700 Gen 5"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"baldur"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"TB323FU"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"baldur_prc_wifi"

  #
  # Simple Frame Buffer (NT36523 CSOT 3K, 1904x3040 portrait, Display_Reserved 0xFC800000)
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1904
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|3040
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"

  #
  # UniXNU device model (AdvancedLogDxe export file names)
  #
  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDeviceModel|"baldur"

[LibraryClasses]
  #
  # Memory Libraries
  #
  MemoryMapLib|baldurPkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|baldurPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

  #
  # UniXNU
  #
  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf
  HobLib|MdePkg/Library/DxeHobLib/DxeHobLib.inf
  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf

  #
  # Advanced Logger collection and QR export (docs/porting/log-capture)
  #
  AdvancedLoggerAccessLib|AdvLoggerPkg/Library/AdvancedLoggerAccessLib/AdvancedLoggerAccessLib.inf
  QrEncoderLib|MsGraphicsPkg/Library/QrEncoderLib/QrEncoderLib.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLibNull/AdvancedLoggerHdwPortLibNull.inf
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf

[LibraryClasses.common.DXE_CORE]
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.inf

[LibraryClasses.common.DXE_DRIVER]
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf

[LibraryClasses.common.UEFI_APPLICATION]
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf

[Components]
  #
  # UniXNU (required integration, docs/porting/uefi-firmware.md)
  #
  UniXNUPkg/Application/UniXNU/UniXNU.inf
  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf {
    <LibraryClasses>
      # TB323FU: no UART, so print straight to the panel (FrameBufferSerialPortLib) instead of
      # the Advanced Logger buffer, whose hardware port is Null here.
      DebugLib|MdePkg/Library/BaseDebugLibSerialPort/BaseDebugLibSerialPort.inf
  }
  UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf {
    <LibraryClasses>
      # TB323FU: no UART, so print straight to the panel (FrameBufferSerialPortLib) instead of
      # the Advanced Logger buffer, whose hardware port is Null here.
      DebugLib|MdePkg/Library/BaseDebugLibSerialPort/BaseDebugLibSerialPort.inf
  }
  UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
  DarwinBootPkg/Driver/DarwinBoot.inf

  #
  # DiskIoDxe, PartitionDxe, EnglishDxe and Fat.inf are built from source by SiliciumPkg.dsc.inc [Components].
  #
