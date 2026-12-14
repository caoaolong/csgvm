class ClassLiteral {
    public static void main(String[] args) {
        System.out.println(ClassLiteral.class == ClassLiteral.class);
        System.out.println(int.class == int.class);
        System.out.println(int.class != long.class);
        System.out.println(void.class == void.class);
        System.out.println(int[].class == int[].class);
        System.out.println(String[].class == String[].class);
        System.out.println(Object.class == Object.class);
    }
}
