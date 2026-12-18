  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf
  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  # 2026-12-12: kept. Removing it makes DxeCore assert ("Capsule Arch Protocol not
  # present!" DxeMain.c(993)); its ExitBootServices line "Lock Capsule Interface"
  # is the normal notification path (UniXNU-tb710fu docs/KERNEL_BOOT.md).
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/SerialDxe/SerialDxe.inf
  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF SiliciumPkg/Drivers/KeypadDeviceDxe/KeypadDeviceDxe.inf
  INF SiliciumPkg/Drivers/KeypadDxe/KeypadDxe.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  #
  # Block stack for the UniXNU payload volume:
  #   Tb375fcRamDisk -> DiskIoDxe -> PartitionDxe -> Fat -> SimpleFileSystem
  #
  # Tb375fcRamDisk publishes the fixed boot-image ramdisk window (0x66F00000,
  # 62 MiB) itself: the SEC entry-argument HOB that UniXNURamDiskDxe depends on
  # is never built on MT6897 (Sec/AArch64/ModuleEntryPoint.S overwrites x0), and
  # an HOB rebuilt later cannot help because UniXNURamDiskDxe is an APRIORI
  # module that runs before every ordinary DXE driver.
  #
  INF tb375fcPkg/Drivers/Tb375fcRamDisk/Tb375fcRamDisk.inf
  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  #
  # UniXNU menu application. Its registrar (UniXNUDxe) is listed in
  # APRIORI.inc instead, so that it runs before BdsDxe - see the note there.
  #
  INF UniXNUPkg/Application/UniXNU/UniXNU.inf

!if $(ENABLE_ADVANCED_LOG) == 1
  INF UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
!endif

  #
  # The XNU loader is part of the firmware volume (UniXNU "loader = firmware").
  #
  INF DarwinBootPkg/Driver/DarwinBoot.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 0
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf
