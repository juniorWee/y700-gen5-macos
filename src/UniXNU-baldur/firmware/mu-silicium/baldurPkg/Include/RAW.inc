  FILE FREEFORM = A1E235DE-E825-4591-9623-C43175811826 {
    SECTION UI = "SecParti.cfg"
    SECTION RAW = Binaries/baldur/RawFiles/SecParti.cfg
  }

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  FILE FREEFORM = 3A6B1F02-5E4D-4C8B-9B1E-7A0D2C51B9E3 {
    SECTION UI = "Panel_baldur_nt36523_csot_3k_dsc_video_panel.xml"
    SECTION RAW = Binaries/baldur/RawFiles/Panel_baldur_nt36523_csot_3k_dsc_video_panel.xml
  }
!endif
