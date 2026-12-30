#include "loader.h"
#include <stdlib.h>
#include <string.h>

/* 哈希查找；表缺失/未命中时由调用方回退线性扫描（并惰性补建）。 */
uint16_t csg_well_known_id(const char *name)
{
    if (!name || !name[0])
        return WK_NONE;
    /* 预存长度，先比长度与第 6 个字符再内联逐字节比较，避免每次 strlen(tab[i]) /
       memcmp 进入 Cygwin libc。 */
#define CSG_WK_ENTRY(lit, idv)                     \
    {                                              \
        lit, idv, (unsigned char)(sizeof(lit) - 1) \
    }
    static const struct
    {
        const char *name;
        uint16_t id;
        unsigned char len;
    } tab[] = {
        CSG_WK_ENTRY("java/lang/Object", WK_JAVA_LANG_OBJECT),
        CSG_WK_ENTRY("java/lang/Class", WK_JAVA_LANG_CLASS),
        CSG_WK_ENTRY("java/lang/String", WK_JAVA_LANG_STRING),
        CSG_WK_ENTRY("java/lang/Comparable", WK_JAVA_LANG_COMPARABLE),
        CSG_WK_ENTRY("java/lang/Iterable", WK_JAVA_LANG_ITERABLE),
        CSG_WK_ENTRY("java/lang/Cloneable", WK_JAVA_LANG_CLONEABLE),
        CSG_WK_ENTRY("java/lang/AutoCloseable", WK_JAVA_LANG_AUTOCLOSEABLE),
        CSG_WK_ENTRY("java/io/Serializable", WK_JAVA_IO_SERIALIZABLE),
        CSG_WK_ENTRY("java/io/Closeable", WK_JAVA_IO_CLOSEABLE),
        CSG_WK_ENTRY("java/util/Map", WK_JAVA_UTIL_MAP),
        CSG_WK_ENTRY("java/util/Set", WK_JAVA_UTIL_SET),
        CSG_WK_ENTRY("java/util/Collection", WK_JAVA_UTIL_COLLECTION),
        CSG_WK_ENTRY("java/util/Iterator", WK_JAVA_UTIL_ITERATOR),
        CSG_WK_ENTRY("java/util/Enumeration", WK_JAVA_UTIL_ENUMERATION),
        CSG_WK_ENTRY("java/util/Properties", WK_JAVA_UTIL_PROPERTIES),
        CSG_WK_ENTRY("java/util/Hashtable", WK_JAVA_UTIL_HASHTABLE),
        CSG_WK_ENTRY("java/util/Dictionary", WK_JAVA_UTIL_DICTIONARY),
        CSG_WK_ENTRY("java/util/ServiceLoader", WK_JAVA_UTIL_SERVICELOADER),
        CSG_WK_ENTRY("java/lang/annotation/Annotation", WK_JAVA_LANG_ANNOTATION_ANNOTATION),
        CSG_WK_ENTRY("java/lang/reflect/Type", WK_JAVA_LANG_REFLECT_TYPE),
        CSG_WK_ENTRY("java/lang/reflect/ParameterizedType", WK_JAVA_LANG_REFLECT_PARAMETERIZEDTYPE),
        CSG_WK_ENTRY("java/lang/reflect/GenericArrayType", WK_JAVA_LANG_REFLECT_GENERICARRAYTYPE),
        CSG_WK_ENTRY("java/lang/reflect/WildcardType", WK_JAVA_LANG_REFLECT_WILDCARDTYPE),
        CSG_WK_ENTRY("java/lang/reflect/TypeVariable", WK_JAVA_LANG_REFLECT_TYPEVARIABLE),
        CSG_WK_ENTRY("java/lang/reflect/AnnotatedElement", WK_JAVA_LANG_REFLECT_ANNOTATEDELEMENT),
        CSG_WK_ENTRY("java/lang/reflect/AnnotatedType", WK_JAVA_LANG_REFLECT_ANNOTATEDTYPE),
        CSG_WK_ENTRY("java/lang/reflect/GenericDeclaration", WK_JAVA_LANG_REFLECT_GENERICDECLARATION),
        CSG_WK_ENTRY("java/lang/reflect/Member", WK_JAVA_LANG_REFLECT_MEMBER),
        CSG_WK_ENTRY("java/lang/reflect/Method", WK_JAVA_LANG_REFLECT_METHOD),
        CSG_WK_ENTRY("java/lang/reflect/Executable", WK_JAVA_LANG_REFLECT_EXECUTABLE),
        CSG_WK_ENTRY("java/lang/reflect/AccessibleObject", WK_JAVA_LANG_REFLECT_ACCESSIBLEOBJECT),
        CSG_WK_ENTRY("java/lang/reflect/Constructor", WK_JAVA_LANG_REFLECT_CONSTRUCTOR),
        CSG_WK_ENTRY("java/lang/reflect/Field", WK_JAVA_LANG_REFLECT_FIELD),
        CSG_WK_ENTRY("java/lang/reflect/Parameter", WK_JAVA_LANG_REFLECT_PARAMETER),
        CSG_WK_ENTRY("java/lang/invoke/MethodType", WK_JAVA_LANG_INVOKE_METHODTYPE),
        CSG_WK_ENTRY("java/lang/invoke/MethodHandle", WK_JAVA_LANG_INVOKE_METHODHANDLE),
        CSG_WK_ENTRY("java/lang/invoke/MethodHandles$Lookup", WK_JAVA_LANG_INVOKE_METHODHANDLES_LOOKUP),
        CSG_WK_ENTRY("java/lang/invoke/VarHandle", WK_JAVA_LANG_INVOKE_VARHANDLE),
        CSG_WK_ENTRY("java/nio/file/Path", WK_JAVA_NIO_FILE_PATH),
        CSG_WK_ENTRY("java/nio/file/Watchable", WK_JAVA_NIO_FILE_WATCHABLE),
        CSG_WK_ENTRY("java/nio/file/DirectoryStream", WK_JAVA_NIO_FILE_DIRECTORYSTREAM),
        CSG_WK_ENTRY("sun/nio/fs/WindowsPath", WK_SUN_NIO_FS_WINDOWSPATH),
    };
#undef CSG_WK_ENTRY
    switch (name[0])
    {
    case 'j':
        break;
    case 's':
        if (csg_streq(name, "sun/nio/fs/WindowsPath"))
            return WK_SUN_NIO_FS_WINDOWSPATH;
        return WK_NONE;
    default:
        return WK_NONE;
    }
    size_t n = 0;
    while (name[n])
        n++;
    if (n < 6)
        return WK_NONE;
    char c5 = name[5];
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
    {
        if (tab[i].len != n || tab[i].name[5] != c5)
            continue;
        if (csg_streq(tab[i].name, name))
            return tab[i].id;
    }
    return WK_NONE;
}

int cl_is_bootstrap_name(const char *binary_name)
{
    if (!binary_name)
        return 0;
    unsigned char c0 = (unsigned char)binary_name[0];
    if (c0 == 'j')
    {
        if (binary_name[1] == 'a' && binary_name[2] == 'v' && binary_name[3] == 'a')
        {
            if (binary_name[4] == '/')
                return 1;
            if (binary_name[4] == 'x' && binary_name[5] == '/')
                return 1;
            return 0;
        }
        if (binary_name[1] == 'd' && binary_name[2] == 'k' && binary_name[3] == '/')
            return 1;
        return 0;
    }
    if (c0 == 'c')
    {
        return binary_name[1] == 'o' && binary_name[2] == 'm' && binary_name[3] == '/' &&
               binary_name[4] == 's' && binary_name[5] == 'u' && binary_name[6] == 'n' &&
               binary_name[7] == '/';
    }
    if (c0 == 'o')
    {
        if (binary_name[1] != 'r' || binary_name[2] != 'g' || binary_name[3] != '/')
            return 0;
        unsigned char c4 = (unsigned char)binary_name[4];
        if (c4 == 'w')
            return strncmp(binary_name + 5, "3c/dom/", 7) == 0;
        if (c4 == 'x')
            return strncmp(binary_name + 5, "ml/sax/", 7) == 0;
        if (c4 == 'i')
            return strncmp(binary_name + 5, "etf/jgss/", 9) == 0;
        return 0;
    }
    if (c0 == 's')
    {
        return binary_name[1] == 'u' && binary_name[2] == 'n' && binary_name[3] == '/';
    }
    return 0;
}

int cl_is_bootstrap_whitelist(const char *binary_name)
{
    if (!binary_name)
        return 0;
    return strcmp(binary_name, "java/lang/Object") == 0;
}

/* 释放 cp_method_res 数组及其中懒分配的多态 PIC 扩展块 */
void cp_method_res_dispose(void *raw, int cap)
{
    CpMethodRes *arr = (CpMethodRes *)raw;
    if (!arr)
        return;
    for (int i = 0; i < cap; i++)
    {
        if (arr[i].pic)
            free(arr[i].pic);
    }
    free(arr);
}

