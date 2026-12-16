public class CallGenericMethodInferMismatchBad {
    public static void main(String[] args) {
        String result = AGenericVariance.stringBox()
                .mapPoly(x -> AGenericVariance.objectBox());
        System.out.println(result);
    }
}
