public class CallGenericNestedPairCaptureBad {
    public static void main(String[] args) {
        AGenericVariance.extendsStringBox()
                .setPair(AGenericVariance.stringPair());
    }
}
