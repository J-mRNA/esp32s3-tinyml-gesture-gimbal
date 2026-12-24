# idf_component_register(SRCS "LVGL.c"
#                     INCLUDE_DIRS "include")

# 用户配置

# .c递归目录：自动查找所有子目录的.c文件
set(C_RECURSIVE_DIRS
    lvgl
)

# .c非递归目录：只包含直接.c文件，不查找子目录
set(C_NON_RECURSIVE_DIRS
    .
    lv_port
)

# .h递归目录：自动查找所有子目录的.h文件
set(H_RECURSIVE_DIRS
    lvgl
)

# .h非递归目录：只包含直接.h文件，不查找子目录
set(H_NON_RECURSIVE_DIRS
    .
    lv_port
)

# 设置排除编译的文件（单个文件，可选）
set(exclude_srcs
    # aaa.c
    # XX/bbb.c
)

# 设置依赖库
set(requires
    driver
    esp_common
    esp_timer
    LCD
)

# 自动处理逻辑
# 初始化变量
set(ALL_SOURCES "")
set(INCLUDE_DIRS "")

# 1. 处理.c递归目录
foreach(dir ${C_RECURSIVE_DIRS})
    file(GLOB_RECURSE sources "${dir}/*.c")
    list(APPEND ALL_SOURCES ${sources})
endforeach()

# 2. 处理.c非递归目录
foreach(dir ${C_NON_RECURSIVE_DIRS})
    file(GLOB sources "${dir}/*.c")
    list(APPEND ALL_SOURCES ${sources})
endforeach()

# 3. 处理.h递归目录（收集头文件目录）
foreach(dir ${H_RECURSIVE_DIRS})
    # 递归查找所有.h文件
    file(GLOB_RECURSE headers "${dir}/*.h")
    
    # 提取头文件所在目录
    foreach(header ${headers})
        get_filename_component(hdir ${header} DIRECTORY)
        list(APPEND INCLUDE_DIRS ${hdir})
    endforeach()
    
    # 添加基目录（即使没有找到.h文件）
    list(APPEND INCLUDE_DIRS ${dir})
endforeach()

# 4. 处理.h非递归目录（收集头文件目录）
foreach(dir ${H_NON_RECURSIVE_DIRS})
    # 只查找直接.h文件（不递归）
    file(GLOB headers "${dir}/*.h")
    
    # 提取头文件所在目录
    foreach(header ${headers})
        get_filename_component(hdir ${header} DIRECTORY)
        list(APPEND INCLUDE_DIRS ${hdir})
    endforeach()
    
    # 添加基目录（即使没有找到.h文件）
    list(APPEND INCLUDE_DIRS ${dir})
endforeach()

# 5. 清理和去重
if(ALL_SOURCES)
    list(REMOVE_DUPLICATES ALL_SOURCES)
endif()

if(INCLUDE_DIRS)
    list(REMOVE_DUPLICATES INCLUDE_DIRS)
endif()

# 6. 调试输出
# message("源文件总数: ${#ALL_SOURCES}")
# foreach(src ${ALL_SOURCES})
#     message("   ${src}")
# endforeach()
# 
# message("头文件目录: ${INCLUDE_DIRS}")
# foreach(inc ${INCLUDE_DIRS})
#     message("   ${inc}")
# endforeach()

# 注册组件
idf_component_register(
    SRCS ${ALL_SOURCES}
    INCLUDE_DIRS ${INCLUDE_DIRS}
    EXCLUDE_SRCS ${exclude_srcs}
    REQUIRES ${requires}
)

# 编译选项
# -O3: 最高优化级别，最大化性能
# -ffast-math: 加速浮点运算（如果项目中使用了浮点数）
# -Wno-error=format: 不把格式字符串警告当作错误
# -Wno-format: 不显示格式字符串警告
component_compile_options(-O3 -ffast-math -Wno-error=format -Wno-format)
