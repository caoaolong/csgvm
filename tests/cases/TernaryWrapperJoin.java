import java.io.Serializable;

class TernaryWrapperJoin {
    static Long boxedLong(boolean condition, Integer integerValue, Long longValue) {
        return condition ? integerValue : longValue;
    }

    public static void main(String[] args) {
        Integer ten = 10;
        Integer eleven = 11;
        Long twenty = 20L;
        Byte one = 1;
        Character letter = 'A';
        Boolean yes = true;
        Boolean no = false;

        long promotedTrue = true ? ten : twenty;
        long promotedFalse = false ? ten : twenty;
        Long boxedTrue = true ? ten : twenty;
        Long boxedFalse = false ? ten : twenty;
        Number numberJoin = true ? ten : twenty;
        int byteCharPromotion = false ? one : letter;

        Integer sameWrapper = false ? ten : eleven;
        Boolean sameBoolean = false ? yes : no;

        Serializable booleanBranch = true ? yes : ten;
        Serializable numericBranch = false ? yes : twenty;

        Long returned = boxedLong(false, ten, twenty);

        System.out.println(promotedTrue);
        System.out.println(promotedFalse);
        System.out.println(boxedTrue.longValue());
        System.out.println(boxedFalse.longValue());
        Long numberAsLong = (Long) numberJoin;
        System.out.println(numberAsLong.longValue());
        System.out.println(byteCharPromotion);
        System.out.println(sameWrapper.intValue());
        System.out.println(sameBoolean.booleanValue());
        Serializable numberSuperLub = false ? yes : numberJoin;
        Boolean booleanCasted = (Boolean) booleanBranch;
        Long numericCasted = (Long) numericBranch;
        Long numberSuperCasted = (Long) numberSuperLub;
        System.out.println(booleanCasted.booleanValue());
        System.out.println(numericCasted.longValue());
        System.out.println(numberSuperCasted.longValue());
        System.out.println(returned.longValue());
    }
}
