interface EfinalSup {
    int get();
}

public class LambdaEfinalBad {
    public static void main(String[] args) {
        int x = 1;
        EfinalSup f = () -> x;
        x = 2;
        System.out.println(f.get());
    }
}
