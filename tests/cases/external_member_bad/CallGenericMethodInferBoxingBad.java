public class CallGenericMethodInferBoxingBad {
    public static void main(String[] args) {
        String result = AGenericVariance.stringBox()
                .mapPoly(x -> x.length());
        System.out.println(result);
    }
}
