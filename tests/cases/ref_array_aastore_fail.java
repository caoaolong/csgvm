public class RefArrayAastoreFail {
    public static void main(String[] args) {
        /* 运行时数组仍是 RaDog[]，往里塞 RaCat 应抛 ArrayStoreException */
        RaDog[] dogs = new RaDog[1];
        Object[] oa = dogs;
        oa[0] = new RaCat();
        System.out.println("unreachable");
    }
}

class RaCat {
}

class RaDog {
}
