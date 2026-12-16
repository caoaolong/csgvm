package java.lang;

/* csgv 最小 Short：仅支撑装箱推断生成的 valueOf 与测试取值。 */
public final class Short {
    private final short value;

    public Short(short value) {
        this.value = value;
    }

    public static Short valueOf(short value) {
        return new Short(value);
    }

    public short shortValue() {
        return value;
    }
}
