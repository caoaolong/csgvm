class BoxCastConvert {
    public static void main(String[] args) {
        Integer ten = 10;
        Long twenty = 20L;
        Boolean flag = true;

        int unboxed = (int) ten;
        long widenedUnbox = (long) ten;
        byte narrowedUnbox = (byte) (int) ten;
        char charUnbox = (char) (int) ten;
        int charAsInt = (int) charUnbox;
        long longUnbox = (long) twenty;
        int narrowedLongUnbox = (int) (long) twenty;
        boolean booleanUnbox = (boolean) flag;

        Byte narrowedBox = (Byte) (byte) 50;
        Integer boxed = (Integer) 11;
        Long widenedBox = (Long) (long) 22;
        Number numberBox = (Number) 33;
        Object objectBox = (Object) 44;
        Boolean booleanBox = (Boolean) true;

        Number reference = 60;
        Integer narrowedReference = (Integer) reference;

        System.out.println(unboxed);
        System.out.println(widenedUnbox);
        System.out.println(narrowedUnbox);
        System.out.println(charAsInt);
        System.out.println(longUnbox);
        System.out.println(narrowedLongUnbox);
        System.out.println(booleanUnbox);
        System.out.println(narrowedBox.byteValue());
        System.out.println(boxed.intValue());
        System.out.println(widenedBox.longValue());
        System.out.println(numberBox.intValue());
        System.out.println(objectBox == null);
        System.out.println(booleanBox.booleanValue());
        System.out.println(narrowedReference.intValue());
    }
}
