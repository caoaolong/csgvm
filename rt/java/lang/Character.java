package java.lang;

import java.io.Serializable;

/* csgv 最小 Character：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Character implements Serializable {
    private final char value;

    public Character(char value) {
        this.value = value;
    }

    public static Character valueOf(char value) {
        return new Character(value);
    }

    public char charValue() {
        return value;
    }
}
