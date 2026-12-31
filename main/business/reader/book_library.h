#pragma once

#include <cstdint>
#include <string>
#include "infra/storage/sd_paths.h"
#include "reader_types.h"

constexpr const char* kDefaultBooksDir = SD_PATH_BOOKS;

/** @brief 文件传输或删除后使目录页失效，不触发扫描 */
void InvalidateBookLibraryCache();

/** @brief 返回书籍目录的内容变更代次 */
uint32_t BookLibraryRevision();

/** @brief 从路径取无扩展名的文件名作为默认标题 */
std::string TitleFromPath(const char* path);
