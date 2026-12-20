includes("LuisaCompute") -- core graphics library

target('rbc_dllexport_include') -- to include dll_export.h
set_kind('phony')
add_includedirs('LuisaCompute/include', {
    public = true
})
target_end()

includes("rtm") -- core math
includes('ozz_xmake.lua') -- core animation

-- assets thirdparty
includes("tiny_obj_loader")
includes("tinyexr")
includes("tinytiff")
includes("tinyply_xmake.lua")
includes("tinyxml2_xmake.lua")
includes("open_fbx")
includes('tinygltf_xmake.lua')

includes('oidn')
includes('tracy_xmake.lua')
includes('argparse')
