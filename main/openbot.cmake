# OpenBot Puck sources and embedded files, each behind its Kconfig switch.
# CONFIG_* are unset during IDF's early requirements pass, so both lists are
# empty there, which is fine: that pass only reads REQUIRES.
set(OPENBOT_SRCS "")
set(OPENBOT_EMBED "")

if(CONFIG_OPENBOT_SPIKE_SOAK)
    list(APPEND OPENBOT_SRCS spike_soak.c)
endif()

if(CONFIG_OPENBOT_SPIKE_DUAL)
    list(APPEND OPENBOT_SRCS obk_client.c obk_spike.c)
endif()

if(CONFIG_OPENBOT_ORB)
    list(APPEND OPENBOT_SRCS obk_palette.c obk_orb_model.c obk_orb_raster.c face_obk_orb.c)
endif()

if(CONFIG_OPENBOT_HOME_FIELD)
    list(APPEND OPENBOT_SRCS obk_home_raster.c face_obk_home.c)
endif()

if(CONFIG_OPENBOT_HOME_SPEAK_CAPTION)
    list(APPEND OPENBOT_SRCS obk_caption.c obk_home_caption.c)
endif()

if(CONFIG_OPENBOT_HOME_IDLE_CLOCK)
    list(APPEND OPENBOT_SRCS obk_home_idle.c)
endif()

if(CONFIG_OPENBOT_PERSONA)
    list(APPEND OPENBOT_EMBED prompt/openbot-identity.md)
endif()
