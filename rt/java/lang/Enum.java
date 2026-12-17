package java.lang;

/* 教学运行时里的枚举基类：与真实 java.lang.Enum 语义相关的核心成员。
   枚举类由编译器生成为 extends java.lang.Enum，并通过 super(name, ordinal) 初始化。 */
public abstract class Enum {
    private final String enumName;
    private final int enumOrdinal;

    protected Enum(String name, int ordinal) {
        this.enumName = name;
        this.enumOrdinal = ordinal;
    }

    public final String name() {
        return this.enumName;
    }

    public final int ordinal() {
        return this.enumOrdinal;
    }

    public String toString() {
        return name();
    }

    public final int hashCode() {
        return ordinal();
    }
}