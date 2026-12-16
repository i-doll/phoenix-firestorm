# -*- cmake -*-

project(llrender)

include(00-Common)
include(OpenGL)
include(FreeType)
include(LLCommon)
include(LLImage)
include(LLWindow)

set(llrender_SOURCE_FILES
    fsgeometrystore.cpp # <FS:Trish/> FSPerfGeometryStore
    fsgl.cpp # <FS:Trish/> the fork's llgl.cpp code
    fsglslshader.cpp # <FS:Trish/> the fork's llglslshader.cpp code
    fsglretire.cpp # <FS:Trish/> bindless handles released behind GPU fences
    fsglstream.cpp # <FS:Trish/> FSRenderThread
    fsgputimers.cpp # <FS:Trish/> FSRenderGPUTimings
    fsimagegl.cpp # <FS:Trish/> the fork's llimagegl.cpp code
    fsrender.cpp # <FS:Trish/> the fork's llrender.cpp code
    fsrendertarget.cpp # <FS:Trish/> the fork's llrendertarget.cpp code
    fsreversez.cpp # <FS:Trish/> FSRenderReverseZ
    fsshadermgr.cpp # <FS:Trish/> the fork's llshadermgr.cpp code
    fstaajitter.cpp # <FS:Trish/> FSRenderTAA
    fstextureupload.cpp # <FS:Trish/> FSPerfTextureUploadPBO
    fsvertexbuffer.cpp # <FS:Trish/> the fork's llvertexbuffer.cpp code
    llcubemap.cpp
    llcubemaparray.cpp
    llfontbitmapcache.cpp
    llfontfreetype.cpp
    llfontfreetypesvg.cpp
    llfontgl.cpp
    llfontvertexbuffer.cpp
    llfontregistry.cpp
    llgl.cpp
    llglslshader.cpp
    llgltexture.cpp
    llimagegl.cpp
    llrender.cpp
    llrender2dutils.cpp
    llrendernavprim.cpp
    llrendersphere.cpp
    llrendertarget.cpp
    llshadermgr.cpp
    lltexture.cpp
    lltexturemanagerbridge.cpp
    lluiimage.cpp
    llvertexbuffer.cpp
    llglcommonfunc.cpp
    )
    
set(llrender_HEADER_FILES
    fsgddrangeallocator.h # <FS:Trish/> FSPerfGeometryStore, shared with the GPU-driven arenas
    fsgeometrystore.h # <FS:Trish/> FSPerfGeometryStore
    fsgl.h # <FS:Trish/> the fork's llgl.cpp code
    fsglslshader.h # <FS:Trish/> the fork's llglslshader.cpp code
    fsglretire.h # <FS:Trish/> bindless handles released behind GPU fences
    fsglstream.h # <FS:Trish/> FSRenderThread
    fsgputimers.h # <FS:Trish/> FSRenderGPUTimings
    fsimagegl.h # <FS:Trish/> the fork's llimagegl.cpp code
    fsrender.h # <FS:Trish/> the fork's llrender.cpp code
    fsrendertarget.h # <FS:Trish/> the fork's llrendertarget.cpp code
    fsreversez.h # <FS:Trish/> FSRenderReverseZ
    fsshadermgr.h # <FS:Trish/> the fork's llshadermgr.cpp code
    fstaajitter.h # <FS:Trish/> FSRenderTAA
    fsglstream_funcs.inl # <FS:Trish/> FSRenderThread
    fstextureupload.h # <FS:Trish/> FSPerfTextureUploadPBO
    fsvertexbuffer.h # <FS:Trish/> the fork's llvertexbuffer.cpp code
    fsglslshadermembers.h # <FS:Trish/> the fork's LLGLSLShader members, included inside the class
    fsimageglmembers.h # <FS:Trish/> the fork's LLImageGL members, included inside the class
    fsrendermembers.h # <FS:Trish/> the fork's LLRender members, included inside the class
    fsrendertargetmembers.h # <FS:Trish/> the fork's LLRenderTarget members, included inside the class
    fsshadermgrmembers.h # <FS:Trish/> the fork's LLShaderMgr members, included inside the class
    fstexunitmembers.h # <FS:Trish/> the fork's LLTexUnit members, included inside the class
    fsvertexbuffermembers.h # <FS:Trish/> the fork's LLVertexBuffer members, included inside the class
    CMakeLists.txt

    llcubemap.h
    llcubemaparray.h
    llfontgl.h
    llfontvertexbuffer.h
    llfontfreetype.h
    llfontfreetypesvg.h
    llfontbitmapcache.h
    llfontregistry.h
    llgl.h
    llglheaders.h
    llglslshader.h
    llglstates.h
    llgltexture.h
    llgltypes.h
    llimagegl.h
    llrender.h
    llrender2dutils.h
    llrendernavprim.h
    llrendersphere.h
    llshadermgr.h
    lltexture.h
    lltexturemanagerbridge.h
    lluiimage.h
    lluiimage.inl
    llvertexbuffer.h
    llglcommonfunc.h
    )

list(APPEND llrender_SOURCE_FILES ${llrender_HEADER_FILES})

if (BUILD_HEADLESS)
  add_library (llrenderheadless
    ${llrender_SOURCE_FILES}
    )
  target_include_directories(llrenderheadless INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

  target_link_libraries(llrenderheadless
          llcommon
          llimage
          llmath
          llxml
          llfilesystem
          llwindowheadless
          ll::freetype
          OpenGL::GL
          )

  if (USE_PRECOMPILED_HEADERS)
    target_precompile_headers(llrenderheadless REUSE_FROM llprecompiled)
  endif()
endif (BUILD_HEADLESS)

add_library (llrender ${llrender_SOURCE_FILES})
target_include_directories(llrender INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

set_property(TARGET llrender PROPERTY POSITION_INDEPENDENT_CODE ON)

# Libraries on which this library depends, needed for Linux builds
# Sort by high-level to low-level
target_link_libraries(llrender
        llcommon
        llimage
        llmath
        llfilesystem
        llxml
        llwindow
        ll::freetype
        )

if (NOT USE_SDL_WINDOW)
target_link_libraries(llrender
        OpenGL::GL
        )

endif()

if (USE_PRECOMPILED_HEADERS)
 target_precompile_headers(llrender REUSE_FROM llprecompiled)
endif ()

if (LL_TESTS)
  include(LLAddBuildTest)
  LL_ADD_INTEGRATION_TEST(llgltexture "" "llrender")
  # <FS:Beq> Context-free regression tests for pooled-buffer binding and layout.
  if (LINUX AND USE_SDL_WINDOW)
    LL_ADD_INTEGRATION_TEST(llvertexbuffer_pool "" "llrender")
  endif ()
  # </FS:Beq>
endif ()

