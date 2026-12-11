public class RefArrayBasic {
    public static void main(String[] args) {
        Object[] oa = new Object[2];
        oa[0] = "hi";
        oa[1] = new RaAnimal("a");
        System.out.println(oa.length);
        System.out.println((String) oa[0]);

        RaAnimal[] aa = new RaAnimal[2];
        aa[0] = new RaAnimal("x");
        aa[1] = new RaDog("y");
        System.out.println(aa[0].name);
        System.out.println(aa[1].name);

        /* 协变：RaDog[] → RaAnimal[] → Object[] */
        RaDog[] dogs = new RaDog[1];
        dogs[0] = new RaDog("z");
        RaAnimal[] as = dogs;
        Object[] os = dogs;
        System.out.println(as[0].name);
        System.out.println(os.length);

        /* String[] → Object[] */
        String[] ss = new String[1];
        ss[0] = "ok";
        Object[] so = ss;
        System.out.println((String) so[0]);

        System.out.println(aa instanceof RaAnimal[]);
        System.out.println(dogs instanceof RaAnimal[]);
        System.out.println(ss instanceof Object[]);
    }
}

class RaAnimal {
    String name;
    RaAnimal(String n) { this.name = n; }
}

class RaDog extends RaAnimal {
    RaDog(String n) { super(n); }
}
