-- Modules
includes('tools.lua')
-- rbc shader compile tool
includes('clangcxx')
includes("rbcxx")
-- Core & runtime
includes('core') -- 底层数据结构
includes('runtime') -- （图像，动画，插件，场景定义等）运行时功能
includes('render_plugin')
if has_config('rbc_oidn') then
    includes('oidn_plugin')
end
includes('project_plugin')
includes('importer_plugin')

includes("sample_graphics") -- sample world runtime core
includes("extensions") -- python / optional node extensions

if has_config('rbc_tests') then
    includes('tests')
end
