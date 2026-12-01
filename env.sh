# 在项目根目录执行 `source env.sh` 以激活本地 ESP-IDF v5.5 工具链

if [ -n "${ZSH_VERSION:-}" ]; then
    _NOTE4_ROOT="$(cd "$(dirname "${(%):-%x}")" && pwd)"
else
    _NOTE4_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
fi

export IDF_TOOLS_PATH="${_NOTE4_ROOT}/tools/espressif"
export IDF_PATH="${_NOTE4_ROOT}/tools/esp-idf"
export IDF_CCACHE_ENABLE=1
export CCACHE_DIR="${_NOTE4_ROOT}/tools/ccache"
export PATH="${_NOTE4_ROOT}/tools/py312bin:${PATH}"

. "${IDF_PATH}/export.sh"
unset _NOTE4_ROOT
