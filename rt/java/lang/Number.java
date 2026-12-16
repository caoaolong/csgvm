package java.lang;

import java.io.Serializable;

/* csgv 最小 Number：只承载数值包装类的公共父类型与 Serializable 关系。
   完整的 xxxValue 抽象方法和数值转换 API 暂未补齐。 */
public class Number implements Serializable {
    public Number() {
    }

    /* 教学最小实现：具体包装子类均覆盖该方法；保留父类入口便于 Number 类型调用。 */
    public int intValue() {
        return 0;
    }
}
